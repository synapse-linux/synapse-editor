// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE

#include "editor_internal.h"

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/xattr.h>
#include <unistd.h>

static void write_file(const char *path, const void *data, size_t size, mode_t mode) {
    int file = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    assert(file >= 0);
    const unsigned char *cursor = data;
    size_t used = 0;
    while (used < size) {
        ssize_t count = write(file, cursor + used, size - used);
        assert(count > 0);
        used += (size_t)count;
    }
    assert(fchmod(file, mode) == 0);
    assert(fsync(file) == 0);
    assert(close(file) == 0);
}

static char *read_file(const char *path, size_t *size_out) {
    int file = open(path, O_RDONLY | O_CLOEXEC);
    assert(file >= 0);
    struct stat status;
    assert(fstat(file, &status) == 0 && status.st_size >= 0);
    size_t size = (size_t)status.st_size;
    char *data = malloc(size + 1U);
    assert(data != NULL);
    size_t used = 0;
    while (used < size) {
        ssize_t count = read(file, data + used, size - used);
        assert(count > 0);
        used += (size_t)count;
    }
    data[size] = '\0';
    assert(close(file) == 0);
    *size_out = size;
    return data;
}

static void assert_no_temporaries(const char *directory) {
    DIR *stream = opendir(directory);
    assert(stream != NULL);
    struct dirent *entry;
    while ((entry = readdir(stream)) != NULL)
        assert(strncmp(entry->d_name, ".synapse-editor-", 16U) != 0);
    assert(closedir(stream) == 0);
}

int main(void) {
    char root[] = "/tmp/synapse-editor-unit.XXXXXX";
    assert(mkdtemp(root) != NULL);
    assert(chmod(root, 0700) == 0);
    char path[SE_PATH_LIMIT + 1U];
    assert(snprintf(path, sizeof(path), "%s/note.md", root) > 0);
    static const char original[] = "---\nunknown: !future value\n---\n# Héllo\n[[Target]]\n";
    write_file(path, original, sizeof(original) - 1U, 0640);

    int xattrs_supported = setxattr(path, "user.synapse-editor-test", "value", 5U, 0) == 0;
    if (!xattrs_supported) assert(errno == ENOTSUP || errno == EOPNOTSUPP);

    char error[512] = {0};
    se_document document; se_document_init(&document);
    assert(se_document_open(&document, path, error, sizeof(error)) == 0);
    assert(document.size == sizeof(original) - 1U);
    assert(memcmp(document.data, original, document.size) == 0);
    const char *heading = strstr((const char *)document.data, "Héllo");
    assert(heading != NULL);
    size_t start = (size_t)(heading - (const char *)document.data);
    static const unsigned char replacement[] = "Knowledge";
    assert(se_document_replace(&document, start, start + strlen("Héllo"),
                               replacement, sizeof(replacement) - 1U,
                               error, sizeof(error)) == 0);
    assert(se_document_changed(&document));
    assert(se_document_undo(&document, error, sizeof(error)) == 0);
    assert(!se_document_changed(&document));
    assert(se_document_redo(&document, error, sizeof(error)) == 0);
    assert(se_document_changed(&document));
    int wrote = 0;
    assert(se_document_save(&document, &wrote, error, sizeof(error)) == SE_SAVE_OK);
    assert(wrote == 1);
    se_document_free(&document);

    size_t published_size = 0;
    char *published = read_file(path, &published_size);
    assert(strstr(published, "# Knowledge") != NULL);
    assert(strstr(published, "unknown: !future value") != NULL);
    assert(strstr(published, "[[Target]]") != NULL);
    struct stat published_status;
    assert(stat(path, &published_status) == 0);
    assert((published_status.st_mode & 0777) == 0640);
    if (xattrs_supported) {
        char value[8] = {0};
        assert(getxattr(path, "user.synapse-editor-test", value, sizeof(value)) == 5);
        assert(memcmp(value, "value", 5U) == 0);
    }
    free(published);
    assert_no_temporaries(root);

    se_document first, second;
    se_document_init(&first); se_document_init(&second);
    assert(se_document_open(&first, path, error, sizeof(error)) == 0);
    assert(se_document_open(&second, path, error, sizeof(error)) == 0);
    static const unsigned char first_text[] = "FIRST\n";
    static const unsigned char second_text[] = "SECOND\n";
    assert(se_document_replace(&first, 0, first.size, first_text,
                               sizeof(first_text) - 1U, error, sizeof(error)) == 0);
    assert(se_document_replace(&second, 0, second.size, second_text,
                               sizeof(second_text) - 1U, error, sizeof(error)) == 0);
    assert(se_document_save(&first, &wrote, error, sizeof(error)) == SE_SAVE_OK
           && wrote == 1);
    assert(se_document_save(&second, &wrote, error, sizeof(error)) == SE_SAVE_CONFLICT);
    published = read_file(path, &published_size);
    assert(published_size == sizeof(first_text) - 1U
           && memcmp(published, first_text, published_size) == 0);
    free(published);
    se_document_free(&first); se_document_free(&second);
    assert_no_temporaries(root);

    se_document identity; se_document_init(&identity);
    assert(se_document_open(&identity, path, error, sizeof(error)) == 0);
    char replacement_path[SE_PATH_LIMIT + 1U];
    assert(snprintf(replacement_path, sizeof(replacement_path), "%s/replacement.md", root) > 0);
    write_file(replacement_path, first_text, sizeof(first_text) - 1U, 0640);
    assert(rename(replacement_path, path) == 0);
    assert(se_document_replace(&identity, 0, identity.size, second_text,
                               sizeof(second_text) - 1U, error, sizeof(error)) == 0);
    assert(se_document_save(&identity, &wrote, error, sizeof(error)) == SE_SAVE_CONFLICT);
    se_document_free(&identity);
    assert_no_temporaries(root);

    write_file(path, first_text, sizeof(first_text) - 1U, 0600);
    se_document parent_conflict; se_document_init(&parent_conflict);
    assert(se_document_open(&parent_conflict, path, error, sizeof(error)) == 0);
    assert(se_document_replace(&parent_conflict, 0, parent_conflict.size,
                               second_text, sizeof(second_text) - 1U,
                               error, sizeof(error)) == 0);
    assert(chmod(root, 0777) == 0);
    assert(se_document_save(&parent_conflict, &wrote, error, sizeof(error))
           == SE_SAVE_CONFLICT);
    assert(chmod(root, 0700) == 0);
    se_document_free(&parent_conflict);
    published = read_file(path, &published_size);
    assert(published_size == sizeof(first_text) - 1U
           && memcmp(published, first_text, published_size) == 0);
    free(published);
    assert_no_temporaries(root);

    static const unsigned char unicode[] = {'A', 0xc3U, 0xa9U, 'B', '\n'};
    write_file(path, unicode, sizeof(unicode), 0600);
    se_document split; se_document_init(&split);
    assert(se_document_open(&split, path, error, sizeof(error)) == 0);
    assert(se_document_replace(&split, 2U, 2U, (const unsigned char *)"x", 1U,
                               error, sizeof(error)) != 0);
    assert(se_document_undo(&split, error, sizeof(error)) != 0);
    se_document_free(&split);

    char hardlink_path[SE_PATH_LIMIT + 1U];
    assert(snprintf(hardlink_path, sizeof(hardlink_path), "%s/hard.md", root) > 0);
    assert(link(path, hardlink_path) == 0);
    se_document rejected; se_document_init(&rejected);
    assert(se_document_open(&rejected, path, error, sizeof(error)) != 0);
    assert(unlink(hardlink_path) == 0);

    char symlink_path[SE_PATH_LIMIT + 1U];
    assert(snprintf(symlink_path, sizeof(symlink_path), "%s/link.md", root) > 0);
    assert(symlink("note.md", symlink_path) == 0);
    assert(se_document_open(&rejected, symlink_path, error, sizeof(error)) != 0);
    assert(unlink(symlink_path) == 0);

    char directory[SE_PATH_LIMIT + 1U], directory_link[SE_PATH_LIMIT + 1U];
    assert(snprintf(directory, sizeof(directory), "%s/sub", root) > 0);
    assert(snprintf(directory_link, sizeof(directory_link), "%s/sub-link", root) > 0);
    assert(mkdir(directory, 0700) == 0);
    assert(symlink("sub", directory_link) == 0);
    char nested_path[SE_PATH_LIMIT + 1U];
    assert(snprintf(nested_path, sizeof(nested_path), "%s/note.md", directory_link) > 0);
    assert(se_document_open(&rejected, nested_path, error, sizeof(error)) != 0);
    assert(unlink(directory_link) == 0);
    assert(rmdir(directory) == 0);

    static const unsigned char invalid_utf8[] = {0xc3U, 0x28U};
    write_file(path, invalid_utf8, sizeof(invalid_utf8), 0600);
    assert(se_document_open(&rejected, path, error, sizeof(error)) != 0);
    static const unsigned char embedded_nul[] = {'a', 0, 'b'};
    write_file(path, embedded_nul, sizeof(embedded_nul), 0600);
    assert(se_document_open(&rejected, path, error, sizeof(error)) != 0);
    se_document_free(&rejected);

    static const unsigned char created_content[] =
        "# Created 🚀\n\nUnknown [[future|syntax]].\n";
    se_create_result creation;
    memset(error, 0, sizeof(error));
    assert(se_note_create(root, "Created note.md", created_content,
                          sizeof(created_content) - 1U, 0, &creation,
                          error, sizeof(error)) == SE_SAVE_OK);
    assert(creation.created == 0 && creation.mode == 0600
           && creation.source_bytes == sizeof(created_content) - 1U);
    char created_path[SE_PATH_LIMIT + 1U];
    assert(snprintf(created_path, sizeof(created_path), "%s/Created note.md", root) > 0);
    assert(access(created_path, F_OK) != 0 && errno == ENOENT);
    se_create_result_free(&creation);

    assert(se_note_create(root, "Created note.md", created_content,
                          sizeof(created_content) - 1U, 1, &creation,
                          error, sizeof(error)) == SE_SAVE_OK);
    assert(creation.created == 1 && creation.mode == 0600);
    published = read_file(created_path, &published_size);
    assert(published_size == sizeof(created_content) - 1U
           && memcmp(published, created_content, published_size) == 0);
    free(published);
    assert(stat(created_path, &published_status) == 0
           && (published_status.st_mode & 0777) == 0600
           && published_status.st_nlink == 1);
    se_create_result_free(&creation);
    assert_no_temporaries(root);

    assert(se_note_create(root, "Created note.md", (const unsigned char *)"changed\n",
                          8U, 1, &creation, error, sizeof(error))
           == SE_SAVE_CONFLICT);
    se_create_result_free(&creation);
    published = read_file(created_path, &published_size);
    assert(published_size == sizeof(created_content) - 1U
           && memcmp(published, created_content, published_size) == 0);
    free(published);
    assert_no_temporaries(root);

    assert(mkdir(directory, 0700) == 0);
    assert(se_note_create(root, "sub/Empty.md", NULL, 0, 1, &creation,
                          error, sizeof(error)) == SE_SAVE_OK);
    se_create_result_free(&creation);
    assert(snprintf(nested_path, sizeof(nested_path), "%s/Empty.md", directory) > 0);
    assert(stat(nested_path, &published_status) == 0
           && published_status.st_size == 0
           && (published_status.st_mode & 0777) == 0600);
    assert(unlink(nested_path) == 0);
    assert(rmdir(directory) == 0);

    assert(mkdir(directory, 0700) == 0);
    assert(symlink("sub", directory_link) == 0);
    assert(se_note_create(root, "sub-link/Escape.md", created_content,
                          sizeof(created_content) - 1U, 1, &creation,
                          error, sizeof(error)) == SE_SAVE_ERROR);
    se_create_result_free(&creation);
    assert(unlink(directory_link) == 0);
    assert(rmdir(directory) == 0);

    assert(mkdir(directory, 0700) == 0);
    assert(chmod(directory, 0777) == 0);
    assert(se_note_create(root, "sub/Public.md", created_content,
                          sizeof(created_content) - 1U, 1, &creation,
                          error, sizeof(error)) == SE_SAVE_ERROR);
    se_create_result_free(&creation);
    assert(chmod(directory, 0700) == 0);
    assert(rmdir(directory) == 0);

    const char *invalid_ids[] = {"/absolute.md", "../escape.md", "a//b.md",
                                 "missing-extension", "./dot.md", ".hidden.md",
                                 "trail.md/"};
    for (size_t i = 0; i < sizeof(invalid_ids) / sizeof(invalid_ids[0]); i++) {
        assert(se_note_create(root, invalid_ids[i], created_content,
                              sizeof(created_content) - 1U, 1, &creation,
                              error, sizeof(error)) == SE_SAVE_ERROR);
        se_create_result_free(&creation);
    }
    assert(se_note_create(root, "Invalid.md", invalid_utf8,
                          sizeof(invalid_utf8), 1, &creation,
                          error, sizeof(error)) == SE_SAVE_ERROR);
    se_create_result_free(&creation);
    assert(se_note_create(root, "Nul.md", embedded_nul,
                          sizeof(embedded_nul), 1, &creation,
                          error, sizeof(error)) == SE_SAVE_ERROR);
    se_create_result_free(&creation);

    char created_hash[SE_HASH_HEX_SIZE];
    assert(se_sha256(created_content, sizeof(created_content) - 1U,
                     created_hash) == 0);
    struct stat rename_before;
    assert(stat(created_path, &rename_before) == 0);
    int rename_xattr = setxattr(created_path, "user.synapse-rename-test",
                                "kept", 4U, 0) == 0;
    if (!rename_xattr) assert(errno == ENOTSUP || errno == EOPNOTSUPP);
    se_rename_result renamed;
    assert(se_note_rename(root, "Created note.md", "Renamed note.md",
                          created_hash, 0, &renamed,
                          error, sizeof(error)) == SE_SAVE_OK);
    assert(renamed.renamed == 0
           && renamed.source_bytes == sizeof(created_content) - 1U
           && strcmp(renamed.source_sha256, created_hash) == 0);
    se_rename_result_free(&renamed);
    assert(access(created_path, F_OK) == 0);
    char renamed_path[SE_PATH_LIMIT + 1U];
    assert(snprintf(renamed_path, sizeof(renamed_path),
                    "%s/Renamed note.md", root) > 0);
    assert(access(renamed_path, F_OK) != 0 && errno == ENOENT);

    assert(se_note_rename(root, "Created note.md", "Renamed note.md",
                          created_hash, 1, &renamed,
                          error, sizeof(error)) == SE_SAVE_OK);
    assert(renamed.renamed == 1);
    se_rename_result_free(&renamed);
    assert(access(created_path, F_OK) != 0 && errno == ENOENT);
    struct stat rename_after;
    assert(stat(renamed_path, &rename_after) == 0
           && rename_after.st_dev == rename_before.st_dev
           && rename_after.st_ino == rename_before.st_ino
           && (rename_after.st_mode & 07777) == (rename_before.st_mode & 07777));
    published = read_file(renamed_path, &published_size);
    assert(published_size == sizeof(created_content) - 1U
           && memcmp(published, created_content, published_size) == 0);
    free(published);
    if (rename_xattr) {
        char value[8] = {0};
        assert(getxattr(renamed_path, "user.synapse-rename-test",
                        value, sizeof(value)) == 4);
        assert(memcmp(value, "kept", 4U) == 0);
    }

    static const char zero_hash[] =
        "0000000000000000000000000000000000000000000000000000000000000000";
    assert(se_note_rename(root, "Renamed note.md", "Stale.md", zero_hash,
                          1, &renamed, error, sizeof(error)) == SE_SAVE_CONFLICT);
    se_rename_result_free(&renamed);
    assert(access(renamed_path, F_OK) == 0);
    char occupied_path[SE_PATH_LIMIT + 1U];
    assert(snprintf(occupied_path, sizeof(occupied_path), "%s/Occupied.md", root) > 0);
    write_file(occupied_path, second_text, sizeof(second_text) - 1U, 0600);
    assert(se_note_rename(root, "Renamed note.md", "Occupied.md", created_hash,
                          1, &renamed, error, sizeof(error)) == SE_SAVE_CONFLICT);
    se_rename_result_free(&renamed);
    published = read_file(occupied_path, &published_size);
    assert(published_size == sizeof(second_text) - 1U
           && memcmp(published, second_text, published_size) == 0);
    free(published);
    assert(unlink(occupied_path) == 0);
    assert(link(renamed_path, created_path) == 0);
    assert(se_note_rename(root, "Renamed note.md", "Hardlinked move.md",
                          created_hash, 1, &renamed,
                          error, sizeof(error)) == SE_SAVE_CONFLICT);
    se_rename_result_free(&renamed);
    assert(unlink(created_path) == 0);
    assert(se_note_rename(root, "Renamed note.md", ".hidden.md", created_hash,
                          1, &renamed, error, sizeof(error)) == SE_SAVE_ERROR);
    se_rename_result_free(&renamed);
    assert(se_note_rename(root, "Renamed note.md", "Renamed note.md", created_hash,
                          1, &renamed, error, sizeof(error)) == SE_SAVE_ERROR);
    se_rename_result_free(&renamed);
    assert_no_temporaries(root);

    char attachments_directory[SE_PATH_LIMIT + 1U];
    assert(snprintf(attachments_directory, sizeof(attachments_directory),
                    "%s/attachments", root) > 0);
    assert(mkdir(attachments_directory, 0700) == 0);
    static const unsigned char attachment_content[] = {
        0x00U, 0xffU, 0x89U, 'P', 'N', 'G', '\r', '\n', 0x00U
    };
    char attachment_hash[SE_HASH_HEX_SIZE];
    assert(se_sha256(attachment_content, sizeof(attachment_content),
                     attachment_hash) == 0);
    se_attachment_result attachment;
    assert(se_attachment_import(root, "attachments/diagram.bin",
                                attachment_content, sizeof(attachment_content),
                                NULL, SE_ATTACHMENT_COLLISION_FAIL, 0,
                                &attachment, error, sizeof(error)) == SE_SAVE_OK);
    assert(attachment.imported == 0 && attachment.deduplicated == 0
           && attachment.mode == 0600
           && attachment.source_bytes == sizeof(attachment_content)
           && strcmp(attachment.source_sha256, attachment_hash) == 0);
    char attachment_path[SE_PATH_LIMIT + 1U];
    assert(snprintf(attachment_path, sizeof(attachment_path),
                    "%s/diagram.bin", attachments_directory) > 0);
    assert(access(attachment_path, F_OK) != 0 && errno == ENOENT);
    se_attachment_result_free(&attachment);

    assert(se_attachment_import(root, "attachments/diagram.bin",
                                attachment_content, sizeof(attachment_content),
                                attachment_hash, SE_ATTACHMENT_COLLISION_FAIL, 1,
                                &attachment, error, sizeof(error)) == SE_SAVE_OK);
    assert(attachment.imported == 1 && attachment.deduplicated == 0);
    se_attachment_result_free(&attachment);
    published = read_file(attachment_path, &published_size);
    assert(published_size == sizeof(attachment_content)
           && memcmp(published, attachment_content, published_size) == 0);
    free(published);
    assert(stat(attachment_path, &published_status) == 0
           && (published_status.st_mode & 0777) == 0600
           && published_status.st_nlink == 1);

    assert(se_attachment_import(root, "attachments/diagram.bin",
                                attachment_content, sizeof(attachment_content),
                                attachment_hash,
                                SE_ATTACHMENT_COLLISION_DEDUPLICATE, 1,
                                &attachment, error, sizeof(error)) == SE_SAVE_OK);
    assert(attachment.imported == 0 && attachment.deduplicated == 1);
    se_attachment_result_free(&attachment);
    static const unsigned char other_attachment[] = {0x01U, 0x02U, 0x03U};
    char other_hash[SE_HASH_HEX_SIZE];
    assert(se_sha256(other_attachment, sizeof(other_attachment), other_hash) == 0);
    assert(se_attachment_import(root, "attachments/diagram.bin",
                                other_attachment, sizeof(other_attachment),
                                other_hash, SE_ATTACHMENT_COLLISION_DEDUPLICATE, 1,
                                &attachment, error, sizeof(error))
           == SE_SAVE_CONFLICT);
    se_attachment_result_free(&attachment);
    published = read_file(attachment_path, &published_size);
    assert(published_size == sizeof(attachment_content)
           && memcmp(published, attachment_content, published_size) == 0);
    free(published);

    const char *invalid_attachment_ids[] = {
        "/absolute.bin", "../escape.bin", "a//b.bin", "./dot.bin",
        ".hidden.bin", ".obsidian/data.bin", "note.md", "NOTE.MD", "trail.bin/"
    };
    for (size_t i = 0; i < sizeof(invalid_attachment_ids)
                             / sizeof(invalid_attachment_ids[0]); i++) {
        assert(se_attachment_import(root, invalid_attachment_ids[i],
                                    attachment_content,
                                    sizeof(attachment_content), attachment_hash,
                                    SE_ATTACHMENT_COLLISION_FAIL, 1,
                                    &attachment, error, sizeof(error))
               == SE_SAVE_ERROR);
        se_attachment_result_free(&attachment);
    }
    assert(se_attachment_import(root, "attachments/stale.bin",
                                attachment_content, sizeof(attachment_content),
                                zero_hash, SE_ATTACHMENT_COLLISION_FAIL, 1,
                                &attachment, error, sizeof(error))
           == SE_SAVE_CONFLICT);
    se_attachment_result_free(&attachment);
    assert_no_temporaries(root);
    assert(unlink(attachment_path) == 0);
    assert(rmdir(attachments_directory) == 0);

    assert(unlink(renamed_path) == 0);
    assert(unlink(path) == 0);
    assert(rmdir(root) == 0);
    puts("synapse-editor unit tests: PASS");
    return 0;
}
