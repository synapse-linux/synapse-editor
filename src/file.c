// SPDX-License-Identifier: MIT
#define _GNU_SOURCE

#include "editor_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>

static void set_error(char *error, size_t size, const char *format, ...) {
    if (!error || size == 0) return;
    va_list arguments;
    va_start(arguments, format);
    (void)vsnprintf(error, size, format, arguments);
    va_end(arguments);
}

static int safe_component(const char *value) {
    size_t size = strlen(value);
    if (size == 0 || size > SE_PATH_LIMIT
        || !se_utf8_valid((const unsigned char *)value, size)) return 0;
    for (size_t i = 0; i < size; i++) {
        unsigned char ch = (unsigned char)value[i];
        if (ch < 0x20U || ch == 0x7fU || ch == '/') return 0;
    }
    return strcmp(value, ".") != 0 && strcmp(value, "..") != 0;
}

static int owned_safe_directory(int directory) {
    struct stat status;
    return fstat(directory, &status) == 0 && S_ISDIR(status.st_mode)
           && status.st_uid == geteuid() && (status.st_mode & 0022) == 0;
}

static int markdown_note_id(const char *value) {
    size_t size = value ? strlen(value) : 0;
    if (size < 4U || value[0] == '/' || value[size - 1U] == '/'
        || size > SE_PATH_LIMIT
        || !se_utf8_valid((const unsigned char *)value, size)) return 0;
    unsigned depth = 0;
    const char *component = value;
    for (const char *cursor = value;; cursor++) {
        if (*cursor != '/' && *cursor != '\0') continue;
        size_t component_size = (size_t)(cursor - component);
        if (component_size == 0 || component_size > SE_PATH_LIMIT
            || ++depth > SE_MAX_PATH_DEPTH) return 0;
        char *copy = malloc(component_size + 1U);
        if (!copy) return 0;
        memcpy(copy, component, component_size);
        copy[component_size] = '\0';
        int valid = copy[0] != '.' && safe_component(copy);
        free(copy);
        if (!valid) return 0;
        if (*cursor == '\0') break;
        component = cursor + 1U;
    }
    const unsigned char m = (unsigned char)value[size - 2U];
    const unsigned char d = (unsigned char)value[size - 1U];
    return value[size - 3U] == '.' && (m == 'm' || m == 'M')
           && (d == 'd' || d == 'D');
}

static int attachment_id(const char *value) {
    size_t size = value ? strlen(value) : 0;
    if (size == 0 || value[0] == '/' || value[size - 1U] == '/'
        || size > SE_PATH_LIMIT
        || !se_utf8_valid((const unsigned char *)value, size)) return 0;
    unsigned depth = 0;
    const char *component = value;
    for (const char *cursor = value;; cursor++) {
        if (*cursor != '/' && *cursor != '\0') continue;
        size_t component_size = (size_t)(cursor - component);
        if (component_size == 0 || component_size > SE_PATH_LIMIT
            || ++depth > SE_MAX_PATH_DEPTH) return 0;
        char *copy = malloc(component_size + 1U);
        if (!copy) return 0;
        memcpy(copy, component, component_size);
        copy[component_size] = '\0';
        int valid = copy[0] != '.' && safe_component(copy);
        free(copy);
        if (!valid) return 0;
        if (*cursor == '\0') break;
        component = cursor + 1U;
    }
    if (size >= 3U && value[size - 3U] == '.') {
        unsigned char m = (unsigned char)value[size - 2U];
        unsigned char d = (unsigned char)value[size - 1U];
        if ((m == 'm' || m == 'M') && (d == 'd' || d == 'D')) return 0;
    }
    return 1;
}

static int open_directory_path(const char *path, int *directory_out,
                               char *error, size_t error_size) {
    if (!path || !path[0] || strlen(path) > SE_PATH_LIMIT
        || !se_utf8_valid((const unsigned char *)path, strlen(path))) {
        set_error(error, error_size,
                  "vault path is missing, invalid or exceeds bound");
        return -1;
    }
    char *copy = strdup(path);
    if (!copy) {
        set_error(error, error_size, "cannot allocate bounded vault path");
        return -1;
    }
    int directory = open(path[0] == '/' ? "/" : ".",
                         O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (directory < 0) {
        free(copy);
        set_error(error, error_size, "cannot open vault path origin");
        return -1;
    }
    unsigned depth = 0;
    char *save = NULL;
    for (char *component = strtok_r(copy, "/", &save); component;
         component = strtok_r(NULL, "/", &save)) {
        if (strcmp(component, ".") == 0) continue;
        if (!safe_component(component) || ++depth > SE_MAX_PATH_DEPTH) {
            close(directory); free(copy);
            set_error(error, error_size,
                      "vault path contains an unsafe component or exceeds depth bound");
            return -1;
        }
        int child = openat(directory, component,
                           O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (child < 0) {
            close(directory); free(copy);
            set_error(error, error_size,
                      "cannot open non-symlink vault path component");
            return -1;
        }
        close(directory);
        directory = child;
    }
    free(copy);
    if (!owned_safe_directory(directory)) {
        close(directory);
        set_error(error, error_size,
                  "vault directory must be owned and not group/world writable");
        return -1;
    }
    *directory_out = directory;
    return 0;
}

static int open_note_parent(int vault, const char *note_id,
                            int *directory_out, char **name_out,
                            char *error, size_t error_size) {
    if (!markdown_note_id(note_id)) {
        set_error(error, error_size,
                  "note ID must be a safe relative Markdown path");
        return -1;
    }
    char *path = strdup(note_id);
    if (!path) {
        set_error(error, error_size, "cannot allocate bounded note ID");
        return -1;
    }
    char *slash = strrchr(path, '/');
    char *name = strdup(slash ? slash + 1U : path);
    if (!name) {
        free(path);
        set_error(error, error_size, "cannot allocate bounded note name");
        return -1;
    }
    if (slash) *slash = '\0';
    int directory = fcntl(vault, F_DUPFD_CLOEXEC, 3);
    if (directory < 0) {
        free(path); free(name);
        set_error(error, error_size, "cannot duplicate vault descriptor");
        return -1;
    }
    if (slash) {
        char *save = NULL;
        for (char *component = strtok_r(path, "/", &save); component;
             component = strtok_r(NULL, "/", &save)) {
            int child = openat(directory, component,
                               O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
            if (child < 0 || !owned_safe_directory(child)) {
                if (child >= 0) close(child);
                close(directory); free(path); free(name);
                set_error(error, error_size,
                          "note parent must exist, be owned and contain no symlink");
                return -1;
            }
            close(directory);
            directory = child;
        }
    }
    free(path);
    if (!owned_safe_directory(directory)) {
        close(directory); free(name);
        set_error(error, error_size,
                  "note parent must be owned and not group/world writable");
        return -1;
    }
    *directory_out = directory;
    *name_out = name;
    return 0;
}

static int open_attachment_parent(int vault, const char *object_id,
                                  int *directory_out, char **name_out,
                                  char *error, size_t error_size) {
    if (!attachment_id(object_id)) {
        set_error(error, error_size,
                  "attachment ID must be a safe relative non-Markdown path");
        return -1;
    }
    char *path = strdup(object_id);
    if (!path) {
        set_error(error, error_size, "cannot allocate bounded attachment ID");
        return -1;
    }
    char *slash = strrchr(path, '/');
    char *name = strdup(slash ? slash + 1U : path);
    if (!name) {
        free(path);
        set_error(error, error_size, "cannot allocate bounded attachment name");
        return -1;
    }
    if (slash) *slash = '\0';
    int directory = fcntl(vault, F_DUPFD_CLOEXEC, 3);
    if (directory < 0) {
        free(path); free(name);
        set_error(error, error_size, "cannot duplicate vault descriptor");
        return -1;
    }
    if (slash) {
        char *save = NULL;
        for (char *component = strtok_r(path, "/", &save); component;
             component = strtok_r(NULL, "/", &save)) {
            int child = openat(directory, component,
                               O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
            if (child < 0 || !owned_safe_directory(child)) {
                if (child >= 0) close(child);
                close(directory); free(path); free(name);
                set_error(error, error_size,
                          "attachment parent must exist, be owned and contain no symlink");
                return -1;
            }
            close(directory);
            directory = child;
        }
    }
    free(path);
    if (!owned_safe_directory(directory)) {
        close(directory); free(name);
        set_error(error, error_size,
                  "attachment parent must be owned and not group/world writable");
        return -1;
    }
    *directory_out = directory;
    *name_out = name;
    return 0;
}

static int note_parent_matches_path(const char *vault_path,
                                    const char *note_id, int expected) {
    int vault = -1;
    int observed = -1;
    char *name = NULL;
    char ignored[64] = {0};
    if (open_directory_path(vault_path, &vault, ignored, sizeof(ignored)) != 0
        || open_note_parent(vault, note_id, &observed, &name,
                            ignored, sizeof(ignored)) != 0) {
        if (vault >= 0) close(vault);
        if (observed >= 0) close(observed);
        free(name);
        return 0;
    }
    struct stat expected_status;
    struct stat observed_status;
    int matches = fstat(expected, &expected_status) == 0
                  && fstat(observed, &observed_status) == 0
                  && expected_status.st_dev == observed_status.st_dev
                  && expected_status.st_ino == observed_status.st_ino;
    close(observed);
    close(vault);
    free(name);
    return matches;
}

static int attachment_parent_matches_path(const char *vault_path,
                                          const char *object_id, int expected) {
    int vault = -1;
    int observed = -1;
    char *name = NULL;
    char ignored[64] = {0};
    if (open_directory_path(vault_path, &vault, ignored, sizeof(ignored)) != 0
        || open_attachment_parent(vault, object_id, &observed, &name,
                                  ignored, sizeof(ignored)) != 0) {
        if (vault >= 0) close(vault);
        if (observed >= 0) close(observed);
        free(name);
        return 0;
    }
    struct stat expected_status;
    struct stat observed_status;
    int matches = fstat(expected, &expected_status) == 0
                  && fstat(observed, &observed_status) == 0
                  && expected_status.st_dev == observed_status.st_dev
                  && expected_status.st_ino == observed_status.st_ino;
    close(observed);
    close(vault);
    free(name);
    return matches;
}

static int open_parent(const char *path, int *directory_out, char **name_out,
                       char *error, size_t error_size) {
    if (!path || !path[0] || strlen(path) > SE_PATH_LIMIT
        || !se_utf8_valid((const unsigned char *)path, strlen(path))) {
        set_error(error, error_size, "file path is missing, invalid or exceeds bound");
        return -1;
    }
    const char *slash = strrchr(path, '/');
    const char *name = slash ? slash + 1U : path;
    if (!safe_component(name)) {
        set_error(error, error_size, "file name is invalid or unsafe");
        return -1;
    }
    size_t parent_size = slash ? (size_t)(slash - path) : 1U;
    const char *parent_source = slash ? path : ".";
    if (slash == path) parent_size = 1U;
    char *parent = malloc(parent_size + 1U);
    char *name_copy = strdup(name);
    if (!parent || !name_copy) {
        free(parent); free(name_copy);
        set_error(error, error_size, "cannot allocate bounded file path");
        return -1;
    }
    if (slash == path) memcpy(parent, "/", 2U);
    else {
        memcpy(parent, parent_source, parent_size);
        parent[parent_size] = '\0';
    }
    int descriptor = open(path[0] == '/' ? "/" : ".",
                          O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (descriptor < 0) {
        free(parent); free(name_copy);
        set_error(error, error_size, "cannot open path origin directory");
        return -1;
    }
    unsigned depth = 0;
    char *save = NULL;
    for (char *component = strtok_r(parent, "/", &save); component;
         component = strtok_r(NULL, "/", &save)) {
        if (strcmp(component, ".") == 0 || component[0] == '\0') continue;
        if (!safe_component(component) || ++depth > SE_MAX_PATH_DEPTH) {
            close(descriptor); free(parent); free(name_copy);
            set_error(error, error_size,
                      "path contains an unsafe component or exceeds depth bound");
            return -1;
        }
        int child = openat(descriptor, component,
                           O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (child < 0) {
            close(descriptor); free(parent); free(name_copy);
            set_error(error, error_size,
                      "cannot open non-symlink path component");
            return -1;
        }
        close(descriptor);
        descriptor = child;
    }
    free(parent);
    struct stat directory_status;
    if (fstat(descriptor, &directory_status) != 0
        || !S_ISDIR(directory_status.st_mode)
        || directory_status.st_uid != geteuid()
        || (directory_status.st_mode & 0022) != 0) {
        close(descriptor); free(name_copy);
        set_error(error, error_size,
                  "parent directory must be owned and not group/world writable");
        return -1;
    }
    *directory_out = descriptor;
    *name_out = name_copy;
    return 0;
}

static int open_regular_at(int directory, const char *name, size_t limit,
                           int *file_out, struct stat *status_out,
                           char *error, size_t error_size) {
    struct stat path_status;
    if (fstatat(directory, name, &path_status, AT_SYMLINK_NOFOLLOW) != 0
        || !S_ISREG(path_status.st_mode) || S_ISLNK(path_status.st_mode)) {
        set_error(error, error_size, "source must be a regular non-symlink file");
        return -1;
    }
    if (path_status.st_uid != geteuid() || path_status.st_nlink != 1) {
        set_error(error, error_size,
                  "source must be owned by the current user and have one link");
        return -1;
    }
    if (path_status.st_size < 0 || (uint64_t)path_status.st_size > limit) {
        set_error(error, error_size, "source file exceeds bounded size");
        return -1;
    }
    int file = openat(directory, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (file < 0) {
        set_error(error, error_size, "cannot open regular source file");
        return -1;
    }
    struct stat opened_status;
    if (fstat(file, &opened_status) != 0 || !S_ISREG(opened_status.st_mode)
        || opened_status.st_dev != path_status.st_dev
        || opened_status.st_ino != path_status.st_ino
        || opened_status.st_uid != geteuid() || opened_status.st_nlink != 1
        || opened_status.st_size < 0
        || (uint64_t)opened_status.st_size > limit) {
        close(file);
        set_error(error, error_size, "source identity changed while opening");
        return -1;
    }
    *file_out = file;
    *status_out = opened_status;
    return 0;
}

static int read_fd_all(int file, const struct stat *initial, size_t limit,
                       unsigned char **data_out, size_t *size_out,
                       char *error, size_t error_size) {
    if (initial->st_size < 0 || (uint64_t)initial->st_size > limit) {
        set_error(error, error_size, "source size exceeds bound");
        return -1;
    }
    size_t expected = (size_t)initial->st_size;
    unsigned char *data = malloc(expected + 1U);
    if (!data) {
        set_error(error, error_size, "cannot allocate bounded source buffer");
        return -1;
    }
    size_t used = 0;
    while (used < expected) {
        ssize_t count = read(file, data + used, expected - used);
        if (count > 0) used += (size_t)count;
        else if (count == 0) break;
        else if (errno != EINTR) {
            free(data);
            set_error(error, error_size, "cannot read source file");
            return -1;
        }
    }
    unsigned char extra;
    ssize_t extra_count;
    do extra_count = read(file, &extra, 1U); while (extra_count < 0 && errno == EINTR);
    struct stat final_status;
    if (used != expected || extra_count != 0 || fstat(file, &final_status) != 0
        || final_status.st_dev != initial->st_dev
        || final_status.st_ino != initial->st_ino
        || !S_ISREG(final_status.st_mode)
        || final_status.st_uid != geteuid() || final_status.st_nlink != 1
        || final_status.st_size != initial->st_size
        || final_status.st_mtim.tv_sec != initial->st_mtim.tv_sec
        || final_status.st_mtim.tv_nsec != initial->st_mtim.tv_nsec
        || final_status.st_ctim.tv_sec != initial->st_ctim.tv_sec
        || final_status.st_ctim.tv_nsec != initial->st_ctim.tv_nsec) {
        free(data);
        set_error(error, error_size, "source changed while reading");
        return -1;
    }
    data[used] = '\0';
    *data_out = data;
    *size_out = used;
    return 0;
}

int se_read_regular_path(const char *path, size_t limit,
                         unsigned char **data_out, size_t *size_out,
                         char *error, size_t error_size) {
    if (!data_out || !size_out) return -1;
    *data_out = NULL; *size_out = 0;
    int directory = -1, file = -1;
    char *name = NULL;
    struct stat status;
    if (open_parent(path, &directory, &name, error, error_size) != 0
        || open_regular_at(directory, name, limit, &file, &status,
                           error, error_size) != 0) {
        if (file >= 0) close(file);
        if (directory >= 0) close(directory);
        free(name);
        return -1;
    }
    int result = read_fd_all(file, &status, limit, data_out, size_out,
                             error, error_size);
    close(file); close(directory); free(name);
    return result;
}

int se_document_open(se_document *document, const char *path,
                     char *error, size_t error_size) {
    if (!document || document->data || document->directory_fd >= 0) {
        set_error(error, error_size, "editor document is already open or invalid");
        return -1;
    }
    int directory = -1, file = -1;
    char *name = NULL;
    struct stat status;
    unsigned char *data = NULL;
    size_t size = 0;
    if (open_parent(path, &directory, &name, error, error_size) != 0
        || open_regular_at(directory, name, SE_DOCUMENT_LIMIT, &file, &status,
                           error, error_size) != 0
        || read_fd_all(file, &status, SE_DOCUMENT_LIMIT, &data, &size,
                       error, error_size) != 0) goto fail;
    if (!se_utf8_valid(data, size)) {
        set_error(error, error_size, "source is not valid non-NUL UTF-8");
        goto fail;
    }
    char hash[SE_HASH_HEX_SIZE];
    if (se_sha256(data, size, hash) != 0) {
        set_error(error, error_size, "cannot hash source document");
        goto fail;
    }
    close(file);
    document->data = data;
    document->size = size;
    document->capacity = size + 1U;
    memcpy(document->base_sha256, hash, sizeof(hash));
    document->base_size = size;
    document->directory_fd = directory;
    document->name = name;
    document->base_device = status.st_dev;
    document->base_inode = status.st_ino;
    return 0;
fail:
    if (file >= 0) close(file);
    if (directory >= 0) close(directory);
    free(name); free(data);
    return -1;
}

static int safe_directory_fd(int directory) {
    return owned_safe_directory(directory);
}

static int verify_current(const se_document *document, int *file_out,
                          struct stat *status_out, char *error,
                          size_t error_size) {
    if (!safe_directory_fd(document->directory_fd)) {
        set_error(error, error_size, "conflict: source parent permissions changed");
        return SE_SAVE_CONFLICT;
    }
    int file = -1;
    struct stat status;
    unsigned char *data = NULL;
    size_t size = 0;
    if (open_regular_at(document->directory_fd, document->name,
                        SE_DOCUMENT_LIMIT, &file, &status,
                        error, error_size) != 0) return SE_SAVE_CONFLICT;
    if (status.st_dev != document->base_device
        || status.st_ino != document->base_inode
        || read_fd_all(file, &status, SE_DOCUMENT_LIMIT, &data, &size,
                       error, error_size) != 0) {
        close(file); free(data);
        set_error(error, error_size, "conflict: source identity or content changed");
        return SE_SAVE_CONFLICT;
    }
    char hash[SE_HASH_HEX_SIZE];
    int matches = se_sha256(data, size, hash) == 0
                  && size == document->base_size
                  && strcmp(hash, document->base_sha256) == 0;
    free(data);
    if (!matches) {
        close(file);
        set_error(error, error_size, "conflict: source content changed since load");
        return SE_SAVE_CONFLICT;
    }
    if (lseek(file, 0, SEEK_SET) < 0) {
        close(file);
        set_error(error, error_size, "cannot rewind verified source file");
        return SE_SAVE_ERROR;
    }
    *file_out = file;
    *status_out = status;
    return SE_SAVE_OK;
}

static int copy_xattrs(int source, int destination, char *error,
                       size_t error_size) {
    ssize_t names_size = flistxattr(source, NULL, 0);
    if (names_size < 0) {
        if (errno == ENOTSUP) return 0;
        set_error(error, error_size, "cannot enumerate source extended attributes");
        return -1;
    }
    if ((size_t)names_size > SE_MAX_XATTR_NAMES) {
        set_error(error, error_size, "extended attribute names exceed bound");
        return -1;
    }
    if (names_size == 0) return 0;
    char *names = malloc((size_t)names_size);
    if (!names) return -1;
    ssize_t loaded = flistxattr(source, names, (size_t)names_size);
    if (loaded != names_size) {
        free(names);
        set_error(error, error_size, "extended attributes changed while reading");
        return -1;
    }
    size_t offset = 0, aggregate = 0;
    while (offset < (size_t)names_size) {
        size_t remaining = (size_t)names_size - offset;
        size_t name_size = strnlen(names + offset, remaining);
        if (name_size == 0 || name_size == remaining) {
            free(names);
            set_error(error, error_size, "extended attribute name list is invalid");
            return -1;
        }
        const char *name = names + offset;
        ssize_t value_size = fgetxattr(source, name, NULL, 0);
        if (value_size < 0 || (size_t)value_size > SE_MAX_XATTR_BYTES - aggregate) {
            free(names);
            set_error(error, error_size, "extended attribute data exceeds bound");
            return -1;
        }
        void *value = value_size ? malloc((size_t)value_size) : NULL;
        if (value_size && !value) { free(names); return -1; }
        if (fgetxattr(source, name, value, (size_t)value_size) != value_size) {
            free(value); free(names);
            set_error(error, error_size, "extended attribute changed while copying");
            return -1;
        }
        if (fsetxattr(destination, name, value, (size_t)value_size, 0) != 0) {
            free(value); free(names);
            set_error(error, error_size, "cannot preserve source extended attribute");
            return -1;
        }
        free(value);
        aggregate += (size_t)value_size;
        offset += name_size + 1U;
    }
    free(names);
    return 0;
}

static int random_bytes(void *output, size_t size) {
    unsigned char *cursor = output;
    size_t used = 0;
    while (used < size) {
        ssize_t count = getrandom(cursor + used, size - used, 0);
        if (count > 0) used += (size_t)count;
        else if (count < 0 && errno == EINTR) continue;
        else return -1;
    }
    return 0;
}

static int create_temporary(int directory, char name[96], char *error,
                            size_t error_size) {
    for (unsigned attempt = 0; attempt < 16U; attempt++) {
        unsigned char nonce[12];
        if (random_bytes(nonce, sizeof(nonce)) != 0) break;
        char hex[sizeof(nonce) * 2U + 1U];
        for (size_t i = 0; i < sizeof(nonce); i++)
            (void)snprintf(hex + i * 2U, 3U, "%02x", nonce[i]);
        hex[sizeof(nonce) * 2U] = '\0';
        int length = snprintf(name, 96, ".synapse-editor-%ld-%s.tmp",
                              (long)getpid(), hex);
        if (length < 0 || length >= 96) break;
        int file = openat(directory, name,
                          O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
                          0600);
        if (file >= 0) return file;
        if (errno != EEXIST) break;
    }
    set_error(error, error_size, "cannot create private atomic-write temporary");
    return -1;
}

static int write_all(int file, const unsigned char *data, size_t size) {
    size_t offset = 0;
    while (offset < size) {
        ssize_t count = write(file, data + offset, size - offset);
        if (count > 0) offset += (size_t)count;
        else if (count < 0 && errno == EINTR) continue;
        else return -1;
    }
    return 0;
}

static int exchange_names(int directory, const char *left, const char *right) {
#ifdef SYS_renameat2
    return (int)syscall(SYS_renameat2, directory, left, directory, right,
                        RENAME_EXCHANGE);
#else
    (void)directory; (void)left; (void)right;
    errno = ENOSYS;
    return -1;
#endif
}

static int publish_new_name(int directory, const char *temporary,
                            const char *target) {
#ifdef SYS_renameat2
    return (int)syscall(SYS_renameat2, directory, temporary,
                        directory, target, RENAME_NOREPLACE);
#else
    (void)directory; (void)temporary; (void)target;
    errno = ENOSYS;
    return -1;
#endif
}

static int exchanged_original_matches(const se_document *document,
                                       const char *temporary) {
    int file = openat(document->directory_fd, temporary,
                      O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (file < 0) return 0;
    struct stat status;
    unsigned char *data = NULL;
    size_t size = 0;
    char error[64] = {0};
    int valid = fstat(file, &status) == 0
                && status.st_dev == document->base_device
                && status.st_ino == document->base_inode
                && read_fd_all(file, &status, SE_DOCUMENT_LIMIT,
                               &data, &size, error, sizeof(error)) == 0;
    char hash[SE_HASH_HEX_SIZE];
    valid = valid && se_sha256(data, size, hash) == 0
            && size == document->base_size
            && strcmp(hash, document->base_sha256) == 0;
    free(data); close(file);
    return valid;
}

static int64_t monotonic_ms(void) {
    struct timespec value;
    if (clock_gettime(CLOCK_MONOTONIC, &value) != 0) return -1;
    return (int64_t)value.tv_sec * 1000 + value.tv_nsec / 1000000;
}

static int document_conflict_state(se_document *document, int *changed,
                                   char *error, size_t error_size) {
    int source = -1;
    struct stat status;
    char detail[256] = {0};
    int result = verify_current(document, &source, &status,
                                detail, sizeof(detail));
    if (source >= 0) close(source);
    if (result == SE_SAVE_OK) {
        *changed = 0;
        return 0;
    }
    if (result == SE_SAVE_CONFLICT) {
        *changed = 1;
        return 0;
    }
    set_error(error, error_size, "%s",
              detail[0] ? detail : "cannot verify watched source");
    return -1;
}

int se_document_watch(se_document *document, int timeout_ms, int *changed,
                      char *error, size_t error_size) {
    if (!document || !document->data || document->directory_fd < 0 || !changed
        || timeout_ms < 0 || timeout_ms > SE_WATCH_TIMEOUT_MAX_MS) {
        set_error(error, error_size, "watch request is invalid or exceeds 30 seconds");
        return -1;
    }
    *changed = 0;
    int watcher = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (watcher < 0) {
        set_error(error, error_size, "cannot initialize bounded source watcher");
        return -1;
    }
    char descriptor_path[64];
    int length = snprintf(descriptor_path, sizeof(descriptor_path),
                          "/proc/self/fd/%d", document->directory_fd);
    uint32_t mask = IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE
                    | IN_CREATE | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF;
    int watch = length < 0 || (size_t)length >= sizeof(descriptor_path)
                ? -1 : inotify_add_watch(watcher, descriptor_path, mask);
    if (watch < 0) {
        close(watcher);
        set_error(error, error_size, "cannot watch source parent directory");
        return -1;
    }
    int initial_state = document_conflict_state(document, changed,
                                                error, error_size);
    if (initial_state != 0 || *changed || timeout_ms == 0) {
        inotify_rm_watch(watcher, watch);
        close(watcher);
        return initial_state != 0 ? -1 : 0;
    }
    int64_t started = monotonic_ms();
    if (started < 0) {
        inotify_rm_watch(watcher, watch); close(watcher);
        set_error(error, error_size, "cannot read monotonic watcher clock");
        return -1;
    }
    union {
        max_align_t alignment;
        unsigned char bytes[16U * 1024U];
    } events;
    for (;;) {
        int64_t now = monotonic_ms();
        if (now < 0) {
            set_error(error, error_size, "cannot read monotonic watcher clock");
            break;
        }
        int64_t elapsed = now - started;
        if (elapsed >= timeout_ms) {
            inotify_rm_watch(watcher, watch); close(watcher);
            return 0;
        }
        int remaining = timeout_ms - (int)elapsed;
        struct pollfd descriptor = {.fd = watcher, .events = POLLIN};
        int ready;
        do ready = poll(&descriptor, 1, remaining); while (ready < 0 && errno == EINTR);
        if (ready == 0) {
            inotify_rm_watch(watcher, watch); close(watcher);
            return 0;
        }
        if (ready < 0 || (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL))) {
            set_error(error, error_size, "source watcher failed while waiting");
            break;
        }
        ssize_t count;
        do count = read(watcher, events.bytes, sizeof(events.bytes));
        while (count < 0 && errno == EINTR);
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        if (count <= 0) {
            set_error(error, error_size, "source watcher returned invalid event data");
            break;
        }
        size_t offset = 0;
        int overflow = 0;
        while (offset + sizeof(struct inotify_event) <= (size_t)count) {
            const struct inotify_event *event =
                (const struct inotify_event *)(const void *)(events.bytes + offset);
            size_t event_size = sizeof(*event) + event->len;
            if (event_size > (size_t)count - offset) { overflow = 1; break; }
            if (event->mask & (IN_Q_OVERFLOW | IN_IGNORED
                               | IN_DELETE_SELF | IN_MOVE_SELF)) overflow = 1;
            offset += event_size;
        }
        if (overflow) {
            *changed = 1;
            inotify_rm_watch(watcher, watch); close(watcher);
            return 0;
        }
        if (document_conflict_state(document, changed, error, error_size) != 0)
            break;
        if (*changed) {
            inotify_rm_watch(watcher, watch); close(watcher);
            return 0;
        }
    }
    inotify_rm_watch(watcher, watch);
    close(watcher);
    return -1;
}

int se_document_save(se_document *document, int *wrote,
                     char *error, size_t error_size) {
    if (!document || !document->data || document->directory_fd < 0
        || !document->name || !wrote) {
        set_error(error, error_size, "editor document is not open");
        return SE_SAVE_ERROR;
    }
    *wrote = 0;
    int source = -1;
    struct stat source_status;
    int verified = verify_current(document, &source, &source_status,
                                  error, error_size);
    if (verified != SE_SAVE_OK) return verified;
    if (!se_document_changed(document)) {
        close(source);
        return SE_SAVE_OK;
    }
    char temporary[96] = {0};
    int temporary_file = create_temporary(document->directory_fd, temporary,
                                          error, error_size);
    if (temporary_file < 0) { close(source); return SE_SAVE_ERROR; }
    int prepare_error = 0;
    errno = 0;
    if (write_all(temporary_file, document->data, document->size) != 0)
        prepare_error = errno ? errno : EIO;
    errno = 0;
    if (!prepare_error
        && fchmod(temporary_file, source_status.st_mode & 0777) != 0)
        prepare_error = errno ? errno : EIO;
    errno = 0;
    if (!prepare_error
        && copy_xattrs(source, temporary_file, error, error_size) != 0)
        prepare_error = errno ? errno : EIO;
    errno = 0;
    if (!prepare_error && fsync(temporary_file) != 0)
        prepare_error = errno ? errno : EIO;
    (void)close(source);
    errno = 0;
    if (close(temporary_file) != 0 && !prepare_error)
        prepare_error = errno ? errno : EIO;
    if (prepare_error) {
        (void)unlinkat(document->directory_fd, temporary, 0);
        errno = prepare_error;
        if (!error || error_size == 0 || !error[0])
            set_error(error, error_size, "cannot prepare atomic write");
        return SE_SAVE_ERROR;
    }
    int second_source = -1;
    struct stat second_status;
    verified = verify_current(document, &second_source, &second_status,
                              error, error_size);
    if (second_source >= 0) close(second_source);
    if (verified != SE_SAVE_OK) {
        unlinkat(document->directory_fd, temporary, 0);
        return verified;
    }
    if (exchange_names(document->directory_fd, temporary, document->name) != 0) {
        int saved = errno;
        unlinkat(document->directory_fd, temporary, 0);
        errno = saved;
        set_error(error, error_size,
                  "atomic exchange is unavailable; source was not replaced");
        return SE_SAVE_ERROR;
    }
    if (!exchanged_original_matches(document, temporary)) {
        if (exchange_names(document->directory_fd, temporary, document->name) == 0) {
            (void)unlinkat(document->directory_fd, temporary, 0);
            (void)fsync(document->directory_fd);
            set_error(error, error_size,
                      "conflict: source changed during atomic exchange");
            return SE_SAVE_CONFLICT;
        }
        set_error(error, error_size,
                  "atomic conflict rollback failed; original remains at temporary name");
        return SE_SAVE_ERROR;
    }
    if (unlinkat(document->directory_fd, temporary, 0) != 0
        || fsync(document->directory_fd) != 0) {
        set_error(error, error_size, "atomic write committed but directory sync failed");
        return SE_SAVE_ERROR;
    }
    struct stat published;
    if (fstatat(document->directory_fd, document->name, &published,
                AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(published.st_mode)
        || published.st_uid != geteuid() || published.st_nlink != 1
        || se_document_sha256(document, document->base_sha256) != 0) {
        set_error(error, error_size, "cannot verify published source identity");
        return SE_SAVE_ERROR;
    }
    document->base_size = document->size;
    document->base_device = published.st_dev;
    document->base_inode = published.st_ino;
    *wrote = 1;
    return SE_SAVE_OK;
}

void se_create_result_free(se_create_result *result) {
    if (!result) return;
    free(result->note_id);
    memset(result, 0, sizeof(*result));
}

static int remove_created_inode(int directory, const char *name,
                                const struct stat *created) {
    struct stat current;
    if (fstatat(directory, name, &current, AT_SYMLINK_NOFOLLOW) != 0
        || current.st_dev != created->st_dev || current.st_ino != created->st_ino)
        return -1;
    if (unlinkat(directory, name, 0) != 0) return -1;
    return fsync(directory);
}

static int verify_created_note(int directory, const char *name,
                               const struct stat *created,
                               const char *expected_hash, size_t expected_size,
                               char *error, size_t error_size) {
    int file = -1;
    struct stat status;
    unsigned char *data = NULL;
    size_t size = 0;
    if (open_regular_at(directory, name, SE_DOCUMENT_LIMIT, &file, &status,
                        error, error_size) != 0
        || status.st_dev != created->st_dev || status.st_ino != created->st_ino
        || (status.st_mode & 0777) != 0600
        || read_fd_all(file, &status, SE_DOCUMENT_LIMIT, &data, &size,
                       error, error_size) != 0) {
        if (file >= 0) close(file);
        free(data);
        set_error(error, error_size, "cannot verify exclusively created note");
        return -1;
    }
    char hash[SE_HASH_HEX_SIZE];
    int valid = size == expected_size && se_sha256(data, size, hash) == 0
                && strcmp(hash, expected_hash) == 0;
    free(data);
    close(file);
    if (!valid) {
        set_error(error, error_size, "created note content verification failed");
        return -1;
    }
    return 0;
}

int se_note_create(const char *vault_path, const char *note_id,
                   const unsigned char *content, size_t content_size,
                   int write_source, se_create_result *result,
                   char *error, size_t error_size) {
    if (!result || (!content && content_size) || content_size > SE_DOCUMENT_LIMIT
        || (write_source != 0 && write_source != 1)) {
        set_error(error, error_size, "create request is invalid or exceeds bound");
        return SE_SAVE_ERROR;
    }
    memset(result, 0, sizeof(*result));
    result->mode = 0600;
    if (!se_utf8_valid(content, content_size)) {
        set_error(error, error_size,
                  "initial note content is not valid non-NUL UTF-8");
        return SE_SAVE_ERROR;
    }
    if (!markdown_note_id(note_id)) {
        set_error(error, error_size,
                  "note ID must be a safe relative Markdown path");
        return SE_SAVE_ERROR;
    }
    result->note_id = strdup(note_id);
    if (!result->note_id
        || se_sha256(content, content_size, result->source_sha256) != 0) {
        se_create_result_free(result);
        set_error(error, error_size, "cannot allocate or hash create request");
        return SE_SAVE_ERROR;
    }
    result->source_bytes = content_size;

    int vault = -1;
    int directory = -1;
    char *name = NULL;
    if (open_directory_path(vault_path, &vault, error, error_size) != 0
        || open_note_parent(vault, note_id, &directory, &name,
                            error, error_size) != 0) {
        if (vault >= 0) close(vault);
        if (directory >= 0) close(directory);
        free(name);
        return SE_SAVE_ERROR;
    }
    close(vault);

    struct stat existing;
    if (fstatat(directory, name, &existing, AT_SYMLINK_NOFOLLOW) == 0) {
        close(directory); free(name);
        set_error(error, error_size, "conflict: note already exists");
        return SE_SAVE_CONFLICT;
    }
    if (errno != ENOENT) {
        close(directory); free(name);
        set_error(error, error_size, "cannot verify exclusive note destination");
        return SE_SAVE_ERROR;
    }
    if (!write_source) {
        close(directory); free(name);
        return SE_SAVE_OK;
    }

    char temporary[96] = {0};
    int file = create_temporary(directory, temporary, error, error_size);
    if (file < 0) {
        close(directory); free(name);
        return SE_SAVE_ERROR;
    }
    int prepare_error = 0;
    errno = 0;
    if (write_all(file, content, content_size) != 0)
        prepare_error = errno ? errno : EIO;
    errno = 0;
    if (!prepare_error && fchmod(file, 0600) != 0)
        prepare_error = errno ? errno : EIO;
    errno = 0;
    if (!prepare_error && fsync(file) != 0)
        prepare_error = errno ? errno : EIO;
    struct stat created;
    if (!prepare_error && fstat(file, &created) != 0)
        prepare_error = errno ? errno : EIO;
    errno = 0;
    if (close(file) != 0 && !prepare_error)
        prepare_error = errno ? errno : EIO;
    if (prepare_error) {
        (void)unlinkat(directory, temporary, 0);
        close(directory); free(name);
        errno = prepare_error;
        set_error(error, error_size, "cannot prepare exclusive note publication");
        return SE_SAVE_ERROR;
    }
    if (!owned_safe_directory(directory)
        || !note_parent_matches_path(vault_path, note_id, directory)) {
        (void)unlinkat(directory, temporary, 0);
        close(directory); free(name);
        set_error(error, error_size,
                  "conflict: note parent identity or permissions changed");
        return SE_SAVE_CONFLICT;
    }
    if (publish_new_name(directory, temporary, name) != 0) {
        int saved = errno;
        (void)unlinkat(directory, temporary, 0);
        close(directory); free(name);
        if (saved == EEXIST) {
            set_error(error, error_size, "conflict: note already exists");
            return SE_SAVE_CONFLICT;
        }
        errno = saved;
        set_error(error, error_size,
                  "exclusive atomic create is unavailable; note was not published");
        return SE_SAVE_ERROR;
    }
    if (verify_created_note(directory, name, &created, result->source_sha256,
                            result->source_bytes, error, error_size) != 0) {
        if (remove_created_inode(directory, name, &created) == 0)
            set_error(error, error_size,
                      "created note verification failed and was rolled back");
        else
            set_error(error, error_size,
                      "created note verification failed; recovery may be required");
        close(directory); free(name);
        return SE_SAVE_ERROR;
    }
    if (!note_parent_matches_path(vault_path, note_id, directory)) {
        int rolled_back = remove_created_inode(directory, name, &created);
        close(directory); free(name);
        set_error(error, error_size, rolled_back == 0
                  ? "conflict: note parent moved; created note was rolled back"
                  : "note parent moved after create; recovery may be required");
        return rolled_back == 0 ? SE_SAVE_CONFLICT : SE_SAVE_ERROR;
    }
    if (fsync(directory) != 0) {
        int rolled_back = remove_created_inode(directory, name, &created);
        close(directory); free(name);
        set_error(error, error_size, rolled_back == 0
                  ? "directory sync failed and created note was rolled back"
                  : "directory sync failed after create; recovery may be required");
        return SE_SAVE_ERROR;
    }
    if (!note_parent_matches_path(vault_path, note_id, directory)) {
        int rolled_back = remove_created_inode(directory, name, &created);
        close(directory); free(name);
        set_error(error, error_size, rolled_back == 0
                  ? "conflict: note parent moved after sync and was rolled back"
                  : "note parent moved after sync; recovery may be required");
        return rolled_back == 0 ? SE_SAVE_CONFLICT : SE_SAVE_ERROR;
    }
    close(directory); free(name);
    result->created = 1;
    return SE_SAVE_OK;
}

void se_rename_result_free(se_rename_result *result) {
    if (!result) return;
    free(result->source_note_id);
    free(result->destination_note_id);
    memset(result, 0, sizeof(*result));
}

static int valid_lower_sha256(const char *value) {
    if (!value || strlen(value) != 64U) return 0;
    for (size_t i = 0; i < 64U; i++)
        if (!((value[i] >= '0' && value[i] <= '9')
              || (value[i] >= 'a' && value[i] <= 'f'))) return 0;
    return 1;
}

void se_attachment_result_free(se_attachment_result *result) {
    if (!result) return;
    free(result->attachment_id);
    memset(result, 0, sizeof(*result));
}

static int existing_attachment_matches(int directory, const char *name,
                                       const char *expected_hash,
                                       size_t expected_size,
                                       int sync_content) {
    int file = -1;
    struct stat status;
    unsigned char *data = NULL;
    size_t size = 0;
    char ignored[128] = {0};
    if (open_regular_at(directory, name, SE_ATTACHMENT_LIMIT,
                        &file, &status, ignored, sizeof(ignored)) != 0
        || (status.st_mode & 0777) != 0600
        || read_fd_all(file, &status, SE_ATTACHMENT_LIMIT,
                       &data, &size, ignored, sizeof(ignored)) != 0) {
        if (file >= 0) close(file);
        free(data);
        return 0;
    }
    char hash[SE_HASH_HEX_SIZE];
    int matches = size == expected_size && se_sha256(data, size, hash) == 0
                  && strcmp(hash, expected_hash) == 0;
    struct stat current;
    if (matches && sync_content && fsync(file) != 0) matches = 0;
    if (matches
        && (fstatat(directory, name, &current, AT_SYMLINK_NOFOLLOW) != 0
            || current.st_dev != status.st_dev
            || current.st_ino != status.st_ino)) matches = 0;
    free(data);
    close(file);
    return matches;
}

static int verify_imported_attachment(int directory, const char *name,
                                      const struct stat *created,
                                      const char *expected_hash,
                                      size_t expected_size,
                                      char *error, size_t error_size) {
    int file = -1;
    struct stat status;
    unsigned char *data = NULL;
    size_t size = 0;
    if (open_regular_at(directory, name, SE_ATTACHMENT_LIMIT,
                        &file, &status, error, error_size) != 0
        || status.st_dev != created->st_dev || status.st_ino != created->st_ino
        || (status.st_mode & 0777) != 0600
        || read_fd_all(file, &status, SE_ATTACHMENT_LIMIT,
                       &data, &size, error, error_size) != 0) {
        if (file >= 0) close(file);
        free(data);
        set_error(error, error_size,
                  "cannot verify exclusively imported attachment");
        return -1;
    }
    char hash[SE_HASH_HEX_SIZE];
    int valid = size == expected_size && se_sha256(data, size, hash) == 0
                && strcmp(hash, expected_hash) == 0;
    free(data);
    close(file);
    if (!valid) {
        set_error(error, error_size,
                  "imported attachment content verification failed");
        return -1;
    }
    return 0;
}

int se_attachment_import(const char *vault_path, const char *object_id,
                         const unsigned char *content, size_t content_size,
                         const char *expected_sha256, int collision,
                         int write_source, se_attachment_result *result,
                         char *error, size_t error_size) {
    if (result) memset(result, 0, sizeof(*result));
    if (!result || (!content && content_size)
        || content_size > SE_ATTACHMENT_LIMIT
        || (expected_sha256 && !valid_lower_sha256(expected_sha256))
        || (write_source && !expected_sha256)
        || (collision != SE_ATTACHMENT_COLLISION_FAIL
            && collision != SE_ATTACHMENT_COLLISION_DEDUPLICATE)
        || (write_source != 0 && write_source != 1)) {
        set_error(error, error_size,
                  "attachment import request is invalid or exceeds bound");
        return SE_SAVE_ERROR;
    }
    if (!attachment_id(object_id)) {
        set_error(error, error_size,
                  "attachment ID must be a safe relative non-Markdown path");
        return SE_SAVE_ERROR;
    }
    result->attachment_id = strdup(object_id);
    result->source_bytes = content_size;
    result->mode = 0600;
    result->collision = collision;
    if (!result->attachment_id
        || se_sha256(content, content_size, result->source_sha256) != 0) {
        se_attachment_result_free(result);
        set_error(error, error_size,
                  "cannot allocate or hash attachment import request");
        return SE_SAVE_ERROR;
    }
    if (expected_sha256
        && strcmp(expected_sha256, result->source_sha256) != 0) {
        set_error(error, error_size,
                  "conflict: source SHA-256 does not match attachment base");
        return SE_SAVE_CONFLICT;
    }

    int vault = -1;
    int directory = -1;
    char *name = NULL;
    int outcome = SE_SAVE_ERROR;
    if (open_directory_path(vault_path, &vault, error, error_size) != 0
        || open_attachment_parent(vault, object_id, &directory, &name,
                                  error, error_size) != 0) goto cleanup;
    close(vault);
    vault = -1;

    struct stat existing;
    if (fstatat(directory, name, &existing, AT_SYMLINK_NOFOLLOW) == 0) {
        if (collision == SE_ATTACHMENT_COLLISION_DEDUPLICATE
            && attachment_parent_matches_path(vault_path, object_id, directory)
            && existing_attachment_matches(directory, name,
                                           result->source_sha256,
                                           result->source_bytes, write_source)
            && (!write_source || fsync(directory) == 0)
            && attachment_parent_matches_path(vault_path, object_id, directory)
            && existing_attachment_matches(directory, name,
                                           result->source_sha256,
                                           result->source_bytes, 0)) {
            result->deduplicated = 1;
            outcome = SE_SAVE_OK;
        } else {
            set_error(error, error_size,
                      "conflict: attachment destination already exists");
            outcome = SE_SAVE_CONFLICT;
        }
        goto cleanup;
    }
    if (errno != ENOENT) {
        set_error(error, error_size,
                  "cannot verify exclusive attachment destination");
        goto cleanup;
    }
    if (!owned_safe_directory(directory)
        || !attachment_parent_matches_path(vault_path, object_id, directory)) {
        set_error(error, error_size,
                  "conflict: attachment parent identity or permissions changed");
        outcome = SE_SAVE_CONFLICT;
        goto cleanup;
    }
    if (!write_source) {
        outcome = SE_SAVE_OK;
        goto cleanup;
    }

    char temporary[96] = {0};
    int file = create_temporary(directory, temporary, error, error_size);
    if (file < 0) goto cleanup;
    int prepare_error = 0;
    errno = 0;
    if (write_all(file, content, content_size) != 0)
        prepare_error = errno ? errno : EIO;
    errno = 0;
    if (!prepare_error && fchmod(file, 0600) != 0)
        prepare_error = errno ? errno : EIO;
    errno = 0;
    if (!prepare_error && fsync(file) != 0)
        prepare_error = errno ? errno : EIO;
    struct stat created;
    if (!prepare_error && fstat(file, &created) != 0)
        prepare_error = errno ? errno : EIO;
    errno = 0;
    if (close(file) != 0 && !prepare_error)
        prepare_error = errno ? errno : EIO;
    if (prepare_error) {
        (void)unlinkat(directory, temporary, 0);
        errno = prepare_error;
        set_error(error, error_size,
                  "cannot prepare exclusive attachment publication");
        goto cleanup;
    }
    if (!owned_safe_directory(directory)
        || !attachment_parent_matches_path(vault_path, object_id, directory)) {
        (void)unlinkat(directory, temporary, 0);
        set_error(error, error_size,
                  "conflict: attachment parent identity or permissions changed");
        outcome = SE_SAVE_CONFLICT;
        goto cleanup;
    }
    if (publish_new_name(directory, temporary, name) != 0) {
        int saved = errno;
        (void)unlinkat(directory, temporary, 0);
        if (saved == EEXIST
            && collision == SE_ATTACHMENT_COLLISION_DEDUPLICATE
            && attachment_parent_matches_path(vault_path, object_id, directory)
            && existing_attachment_matches(directory, name,
                                           result->source_sha256,
                                           result->source_bytes, 1)
            && fsync(directory) == 0
            && attachment_parent_matches_path(vault_path, object_id, directory)
            && existing_attachment_matches(directory, name,
                                           result->source_sha256,
                                           result->source_bytes, 0)) {
            result->deduplicated = 1;
            outcome = SE_SAVE_OK;
            goto cleanup;
        }
        if (saved == EEXIST) {
            set_error(error, error_size,
                      "conflict: attachment destination already exists");
            outcome = SE_SAVE_CONFLICT;
        } else {
            errno = saved;
            set_error(error, error_size,
                      "exclusive atomic attachment import is unavailable; attachment was not published");
        }
        goto cleanup;
    }
    if (verify_imported_attachment(directory, name, &created,
                                   result->source_sha256, result->source_bytes,
                                   error, error_size) != 0) {
        int rolled_back = remove_created_inode(directory, name, &created);
        set_error(error, error_size, rolled_back == 0
                  ? "attachment verification failed and was rolled back"
                  : "attachment verification failed; recovery may be required");
        goto cleanup;
    }
    if (!attachment_parent_matches_path(vault_path, object_id, directory)) {
        int rolled_back = remove_created_inode(directory, name, &created);
        set_error(error, error_size, rolled_back == 0
                  ? "conflict: attachment parent moved; import was rolled back"
                  : "attachment parent moved after import; recovery may be required");
        outcome = rolled_back == 0 ? SE_SAVE_CONFLICT : SE_SAVE_ERROR;
        goto cleanup;
    }
    if (fsync(directory) != 0) {
        int rolled_back = remove_created_inode(directory, name, &created);
        set_error(error, error_size, rolled_back == 0
                  ? "directory sync failed and attachment import was rolled back"
                  : "directory sync failed after attachment import; recovery may be required");
        goto cleanup;
    }
    if (!attachment_parent_matches_path(vault_path, object_id, directory)
        || verify_imported_attachment(directory, name, &created,
                                      result->source_sha256,
                                      result->source_bytes,
                                      error, error_size) != 0) {
        int rolled_back = remove_created_inode(directory, name, &created);
        set_error(error, error_size, rolled_back == 0
                  ? "conflict: attachment postcondition changed and was rolled back"
                  : "attachment postcondition changed; recovery may be required");
        outcome = rolled_back == 0 ? SE_SAVE_CONFLICT : SE_SAVE_ERROR;
        goto cleanup;
    }
    result->imported = 1;
    outcome = SE_SAVE_OK;

cleanup:
    if (directory >= 0) close(directory);
    if (vault >= 0) close(vault);
    free(name);
    return outcome;
}

static int rename_name_noreplace(int source_directory, const char *source_name,
                                 int destination_directory,
                                 const char *destination_name) {
#ifdef SYS_renameat2
    return (int)syscall(SYS_renameat2, source_directory, source_name,
                        destination_directory, destination_name,
                        RENAME_NOREPLACE);
#else
    (void)source_directory; (void)source_name;
    (void)destination_directory; (void)destination_name;
    errno = ENOSYS;
    return -1;
#endif
}

static int sync_note_parents(int source_directory,
                             int destination_directory) {
    struct stat source_status;
    struct stat destination_status;
    if (fstat(source_directory, &source_status) != 0
        || fstat(destination_directory, &destination_status) != 0)
        return -1;
    if (fsync(destination_directory) != 0) return -1;
    if (source_status.st_dev == destination_status.st_dev
        && source_status.st_ino == destination_status.st_ino) return 0;
    return fsync(source_directory);
}

static int note_entry_absent(int directory, const char *name) {
    struct stat status;
    if (fstatat(directory, name, &status, AT_SYMLINK_NOFOLLOW) == 0) return 0;
    return errno == ENOENT;
}

static int note_entry_identity(int directory, const char *name,
                               const struct stat *expected) {
    struct stat status;
    return fstatat(directory, name, &status, AT_SYMLINK_NOFOLLOW) == 0
           && status.st_dev == expected->st_dev
           && status.st_ino == expected->st_ino;
}

static int verify_note_at(int directory, const char *name,
                          const struct stat *identity, mode_t expected_mode,
                          const char *expected_hash, size_t expected_size,
                          struct stat *observed_out,
                          char *error, size_t error_size) {
    int file = -1;
    struct stat status;
    unsigned char *data = NULL;
    size_t size = 0;
    if (open_regular_at(directory, name, SE_DOCUMENT_LIMIT, &file, &status,
                        error, error_size) != 0
        || status.st_dev != identity->st_dev || status.st_ino != identity->st_ino
        || (status.st_mode & 07777) != (expected_mode & 07777)
        || read_fd_all(file, &status, SE_DOCUMENT_LIMIT, &data, &size,
                       error, error_size) != 0) {
        if (file >= 0) close(file);
        free(data);
        set_error(error, error_size, "note identity or content changed");
        return -1;
    }
    char hash[SE_HASH_HEX_SIZE];
    int valid = size == expected_size && se_sha256(data, size, hash) == 0
                && strcmp(hash, expected_hash) == 0;
    free(data);
    close(file);
    if (!valid) {
        set_error(error, error_size, "note identity or content changed");
        return -1;
    }
    if (observed_out) *observed_out = status;
    return 0;
}

static int rollback_note_rename(int source_directory, const char *source_name,
                                int destination_directory,
                                const char *destination_name,
                                const struct stat *identity) {
    if (!note_entry_identity(destination_directory, destination_name, identity)
        || !note_entry_absent(source_directory, source_name)) return -1;
    if (rename_name_noreplace(destination_directory, destination_name,
                              source_directory, source_name) != 0) return -1;
    if (!note_entry_identity(source_directory, source_name, identity)
        || !note_entry_absent(destination_directory, destination_name)) return -1;
    return sync_note_parents(source_directory, destination_directory);
}

static int renamed_failure(int source_directory, const char *source_name,
                           int destination_directory,
                           const char *destination_name,
                           const struct stat *identity, int safe_result,
                           const char *rolled_back_message,
                           const char *uncertain_message,
                           char *error, size_t error_size) {
    if (rollback_note_rename(source_directory, source_name,
                             destination_directory, destination_name,
                             identity) == 0) {
        set_error(error, error_size, "%s", rolled_back_message);
        return safe_result;
    }
    set_error(error, error_size, "%s", uncertain_message);
    return SE_SAVE_ERROR;
}

int se_note_rename(const char *vault_path, const char *source_note_id,
                   const char *destination_note_id, const char *base_sha256,
                   int write_source, se_rename_result *result,
                   char *error, size_t error_size) {
    if (!result || (write_source != 0 && write_source != 1)
        || !valid_lower_sha256(base_sha256)) {
        set_error(error, error_size, "rename request is invalid or exceeds bound");
        return SE_SAVE_ERROR;
    }
    memset(result, 0, sizeof(*result));
    if (!markdown_note_id(source_note_id)
        || !markdown_note_id(destination_note_id)
        || strcmp(source_note_id, destination_note_id) == 0) {
        set_error(error, error_size,
                  "source and destination must be distinct safe relative Markdown paths");
        return SE_SAVE_ERROR;
    }
    result->source_note_id = strdup(source_note_id);
    result->destination_note_id = strdup(destination_note_id);
    if (!result->source_note_id || !result->destination_note_id) {
        se_rename_result_free(result);
        set_error(error, error_size, "cannot allocate bounded rename request");
        return SE_SAVE_ERROR;
    }

    int vault = -1;
    int source_directory = -1;
    int destination_directory = -1;
    int source_file = -1;
    char *source_name = NULL;
    char *destination_name = NULL;
    unsigned char *source_data = NULL;
    size_t source_size = 0;
    struct stat source_status;
    int outcome = SE_SAVE_ERROR;

    if (open_directory_path(vault_path, &vault, error, error_size) != 0
        || open_note_parent(vault, source_note_id, &source_directory,
                            &source_name, error, error_size) != 0
        || open_note_parent(vault, destination_note_id, &destination_directory,
                            &destination_name, error, error_size) != 0) goto cleanup;
    close(vault);
    vault = -1;

    if (open_regular_at(source_directory, source_name, SE_DOCUMENT_LIMIT,
                        &source_file, &source_status,
                        error, error_size) != 0) {
        set_error(error, error_size,
                  "conflict: source note is unavailable or changed");
        outcome = SE_SAVE_CONFLICT;
        goto cleanup;
    }
    if (read_fd_all(source_file, &source_status, SE_DOCUMENT_LIMIT,
                    &source_data, &source_size, error, error_size) != 0) {
        set_error(error, error_size, "conflict: source note changed while reading");
        outcome = SE_SAVE_CONFLICT;
        goto cleanup;
    }
    if (!se_utf8_valid(source_data, source_size)
        || se_sha256(source_data, source_size, result->source_sha256) != 0) {
        set_error(error, error_size,
                  "source note is not valid bounded non-NUL UTF-8");
        goto cleanup;
    }
    result->source_bytes = source_size;
    if (strcmp(result->source_sha256, base_sha256) != 0) {
        set_error(error, error_size,
                  "conflict: source SHA-256 does not match rename base");
        outcome = SE_SAVE_CONFLICT;
        goto cleanup;
    }

    struct stat destination_existing;
    if (fstatat(destination_directory, destination_name,
                &destination_existing, AT_SYMLINK_NOFOLLOW) == 0) {
        set_error(error, error_size, "conflict: rename destination already exists");
        outcome = SE_SAVE_CONFLICT;
        goto cleanup;
    }
    if (errno != ENOENT) {
        set_error(error, error_size, "cannot verify exclusive rename destination");
        goto cleanup;
    }
    if (!owned_safe_directory(source_directory)
        || !owned_safe_directory(destination_directory)
        || !note_parent_matches_path(vault_path, source_note_id, source_directory)
        || !note_parent_matches_path(vault_path, destination_note_id,
                                     destination_directory)) {
        set_error(error, error_size,
                  "conflict: rename parent identity or permissions changed");
        outcome = SE_SAVE_CONFLICT;
        goto cleanup;
    }
    if (verify_note_at(source_directory, source_name, &source_status,
                       source_status.st_mode, result->source_sha256,
                       result->source_bytes, NULL,
                       error, error_size) != 0) {
        set_error(error, error_size,
                  "conflict: source identity or content changed before rename");
        outcome = SE_SAVE_CONFLICT;
        goto cleanup;
    }
    if (!write_source) {
        outcome = SE_SAVE_OK;
        goto cleanup;
    }

    if (rename_name_noreplace(source_directory, source_name,
                              destination_directory, destination_name) != 0) {
        int saved = errno;
        if (saved == EEXIST || saved == ENOENT || saved == ENOTEMPTY
            || saved == EISDIR || saved == ENOTDIR) {
            set_error(error, error_size,
                      "conflict: source changed or rename destination exists");
            outcome = SE_SAVE_CONFLICT;
        } else {
            errno = saved;
            set_error(error, error_size,
                      "exclusive atomic rename is unavailable; note was not moved");
        }
        goto cleanup;
    }

    struct stat descriptor_status;
    struct stat published_status;
    int published_valid = fstat(source_file, &descriptor_status) == 0
        && descriptor_status.st_dev == source_status.st_dev
        && descriptor_status.st_ino == source_status.st_ino
        && descriptor_status.st_uid == geteuid()
        && descriptor_status.st_nlink == 1
        && (descriptor_status.st_mode & 07777) == (source_status.st_mode & 07777)
        && verify_note_at(destination_directory, destination_name,
                          &source_status, source_status.st_mode,
                          result->source_sha256, result->source_bytes,
                          &published_status, error, error_size) == 0
        && note_entry_absent(source_directory, source_name);
    if (!published_valid) {
        outcome = renamed_failure(source_directory, source_name,
            destination_directory, destination_name, &source_status,
            SE_SAVE_CONFLICT,
            "conflict: source changed during atomic rename and was rolled back",
            "rename verification failed; recovery may be required",
            error, error_size);
        goto cleanup;
    }
    if (!owned_safe_directory(source_directory)
        || !owned_safe_directory(destination_directory)
        || !note_parent_matches_path(vault_path, source_note_id, source_directory)
        || !note_parent_matches_path(vault_path, destination_note_id,
                                     destination_directory)) {
        outcome = renamed_failure(source_directory, source_name,
            destination_directory, destination_name, &source_status,
            SE_SAVE_CONFLICT,
            "conflict: rename parent moved and the note was rolled back",
            "rename parent moved after publication; recovery may be required",
            error, error_size);
        goto cleanup;
    }
    if (sync_note_parents(source_directory, destination_directory) != 0) {
        outcome = renamed_failure(source_directory, source_name,
            destination_directory, destination_name, &source_status,
            SE_SAVE_ERROR,
            "rename directory sync failed and the note was rolled back",
            "rename directory sync failed; recovery may be required",
            error, error_size);
        goto cleanup;
    }
    if (!note_parent_matches_path(vault_path, source_note_id, source_directory)
        || !note_parent_matches_path(vault_path, destination_note_id,
                                     destination_directory)
        || !note_entry_absent(source_directory, source_name)
        || verify_note_at(destination_directory, destination_name,
                          &source_status, source_status.st_mode,
                          result->source_sha256, result->source_bytes,
                          &published_status, error, error_size) != 0) {
        outcome = renamed_failure(source_directory, source_name,
            destination_directory, destination_name, &source_status,
            SE_SAVE_CONFLICT,
            "conflict: rename postcondition changed and was rolled back",
            "rename postcondition changed after sync; recovery may be required",
            error, error_size);
        goto cleanup;
    }
    result->renamed = 1;
    outcome = SE_SAVE_OK;

cleanup:
    free(source_data);
    if (source_file >= 0) close(source_file);
    if (source_directory >= 0) close(source_directory);
    if (destination_directory >= 0) close(destination_directory);
    if (vault >= 0) close(vault);
    free(source_name);
    free(destination_name);
    return outcome;
}

int se_internal_markdown_note_id(const char *value) {
    return markdown_note_id(value);
}

int se_internal_open_directory_path(const char *path, int *directory_out,
                                    char *error, size_t error_size) {
    return open_directory_path(path, directory_out, error, error_size);
}

int se_internal_open_note_parent(int vault, const char *note_id,
                                 int *directory_out, char **name_out,
                                 char *error, size_t error_size) {
    return open_note_parent(vault, note_id, directory_out, name_out,
                            error, error_size);
}

int se_internal_note_parent_matches_path(const char *vault_path,
                                         const char *note_id, int expected) {
    return note_parent_matches_path(vault_path, note_id, expected);
}

int se_internal_owned_safe_directory(int directory) {
    return owned_safe_directory(directory);
}

int se_internal_open_regular_at(int directory, const char *name, size_t limit,
                                int *file_out, struct stat *status_out,
                                char *error, size_t error_size) {
    return open_regular_at(directory, name, limit, file_out, status_out,
                           error, error_size);
}

int se_internal_read_fd_all(int file, const struct stat *initial, size_t limit,
                            unsigned char **data_out, size_t *size_out,
                            char *error, size_t error_size) {
    return read_fd_all(file, initial, limit, data_out, size_out,
                       error, error_size);
}

int se_internal_copy_xattrs(int source, int destination,
                            char *error, size_t error_size) {
    return copy_xattrs(source, destination, error, error_size);
}

int se_internal_create_temporary(int directory, char name[96],
                                 char *error, size_t error_size) {
    return create_temporary(directory, name, error, error_size);
}

int se_internal_write_all(int file, const unsigned char *data, size_t size) {
    return write_all(file, data, size);
}

int se_internal_exchange_names(int directory, const char *left,
                               const char *right) {
    return exchange_names(directory, left, right);
}
