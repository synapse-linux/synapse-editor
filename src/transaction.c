// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "editor_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    int directory;
    int source_file;
    char *name;
    struct stat base_status;
    unsigned char *base_data;
    unsigned char *result_data;
    char temporary[96];
    int temporary_exists;
    int exchanged;
} transaction_file;

static void set_error(char *error, size_t size, const char *format, ...) {
    if (!error || size == 0) return;
    va_list arguments;
    va_start(arguments, format);
    (void)vsnprintf(error, size, format, arguments);
    va_end(arguments);
}

static int valid_sha256(const char *value) {
    if (!value || strlen(value) != 64U) return 0;
    for (size_t i = 0; i < 64U; i++)
        if (!((value[i] >= '0' && value[i] <= '9')
              || (value[i] >= 'a' && value[i] <= 'f'))) return 0;
    return 1;
}

static json_object *parse_json_exact(const unsigned char *data, size_t size) {
    if (!data || size == 0 || size > INT32_MAX) return NULL;
    json_tokener *tokener = json_tokener_new_ex(64);
    if (!tokener) return NULL;
    json_object *root = json_tokener_parse_ex(tokener, (const char *)data, (int)size);
    enum json_tokener_error status = json_tokener_get_error(tokener);
    size_t consumed = json_tokener_get_parse_end(tokener);
    while (consumed < size && (data[consumed] == ' ' || data[consumed] == '\t'
                              || data[consumed] == '\r' || data[consumed] == '\n'))
        consumed++;
    json_tokener_free(tokener);
    if (status != json_tokener_success || !root || consumed != size
        || !json_object_is_type(root, json_type_object)) {
        if (root) json_object_put(root);
        return NULL;
    }
    return root;
}

static const char *json_string(json_object *owner, const char *key,
                               size_t limit, size_t *size_out) {
    json_object *value = NULL;
    if (!json_object_object_get_ex(owner, key, &value)
        || !json_object_is_type(value, json_type_string)) return NULL;
    size_t size = (size_t)json_object_get_string_len(value);
    const char *text = json_object_get_string(value);
    if (!text || size > limit || strlen(text) != size
        || !se_utf8_valid((const unsigned char *)text, size)) return NULL;
    if (size_out) *size_out = size;
    return text;
}

static int json_size(json_object *owner, const char *key, size_t maximum,
                     size_t *result) {
    json_object *value = NULL;
    if (!json_object_object_get_ex(owner, key, &value)
        || !json_object_is_type(value, json_type_int)) return -1;
    int64_t number = json_object_get_int64(value);
    if (number < 0 || (uint64_t)number > maximum) return -1;
    *result = (size_t)number;
    return 0;
}

void se_backlink_plan_init(se_backlink_plan *plan) {
    if (plan) memset(plan, 0, sizeof(*plan));
}

void se_backlink_plan_free(se_backlink_plan *plan) {
    if (!plan) return;
    if (plan->files) for (size_t i = 0; i < plan->file_count; i++) {
        se_backlink_file *file = &plan->files[i];
        free(file->note_id);
        if (file->operations) for (size_t j = 0;
                                   j < file->operation_count; j++) {
            free(file->operations[j].before);
            free(file->operations[j].text);
        }
        free(file->operations);
    }
    free(plan->files);
    free(plan->source_note_id);
    free(plan->destination_note_id);
    se_backlink_plan_init(plan);
}

static unsigned char *copy_bytes(const char *data, size_t size) {
    if (size == 0) return NULL;
    unsigned char *copy = malloc(size);
    if (copy) memcpy(copy, data, size);
    return copy;
}

static int add_bounded(size_t *aggregate, size_t value) {
    if (value > SE_TRANSACTION_BYTES_LIMIT - *aggregate) return -1;
    *aggregate += value;
    return 0;
}

int se_backlink_plan_load(const char *path, se_backlink_plan *plan,
                          char *error, size_t error_size) {
    if (!plan || plan->files || plan->source_note_id
        || plan->destination_note_id) {
        set_error(error, error_size, "backlink rewrite plan state is invalid");
        return SE_SAVE_ERROR;
    }
    unsigned char *data = NULL;
    size_t size = 0;
    if (se_read_regular_path(path, SE_PLAN_LIMIT, &data, &size,
                             error, error_size) != 0) return SE_SAVE_ERROR;
    if (!se_utf8_valid(data, size)
        || se_sha256(data, size, plan->plan_sha256) != 0) {
        free(data);
        set_error(error, error_size,
                  "backlink rewrite plan is not valid bounded UTF-8");
        return SE_SAVE_ERROR;
    }
    json_object *root = parse_json_exact(data, size);
    free(data);
    if (!root || json_object_object_length(root) != 4) {
        if (root) json_object_put(root);
        set_error(error, error_size,
                  "backlink rewrite plan is not exact bounded JSON");
        return SE_SAVE_ERROR;
    }
    const char *schema = json_string(root, "schema", 96U, NULL);
    const char *source = json_string(root, "sourceNoteId", SE_PATH_LIMIT, NULL);
    const char *destination = json_string(root, "destinationNoteId",
                                          SE_PATH_LIMIT, NULL);
    json_object *files = NULL;
    if (!schema || strcmp(schema, "synapse.editor.backlink-rewrite-plan/v1") != 0
        || !source || !destination
        || !se_internal_markdown_note_id(source)
        || !se_internal_markdown_note_id(destination)
        || strcmp(source, destination) == 0
        || !json_object_object_get_ex(root, "files", &files)
        || !json_object_is_type(files, json_type_array)
        || json_object_array_length(files) == 0
        || json_object_array_length(files) > SE_MAX_TRANSACTION_FILES) {
        json_object_put(root);
        set_error(error, error_size,
                  "backlink rewrite plan schema, note IDs or file count is invalid");
        return SE_SAVE_ERROR;
    }
    plan->source_note_id = strdup(source);
    plan->destination_note_id = strdup(destination);
    plan->file_count = json_object_array_length(files);
    plan->files = calloc(plan->file_count, sizeof(*plan->files));
    if (!plan->source_note_id || !plan->destination_note_id || !plan->files) {
        json_object_put(root);
        se_backlink_plan_free(plan);
        set_error(error, error_size, "cannot allocate bounded backlink rewrite plan");
        return SE_SAVE_ERROR;
    }

    size_t aggregate = 0;
    const char *previous_note_id = NULL;
    for (size_t i = 0; i < plan->file_count; i++) {
        json_object *item = json_object_array_get_idx(files, i);
        json_object *operations = NULL;
        const char *note_id = item ? json_string(item, "noteId", SE_PATH_LIMIT, NULL)
                                   : NULL;
        const char *base_hash = item ? json_string(item, "baseSha256", 64U, NULL)
                                     : NULL;
        size_t base_bytes = 0;
        if (!item || !json_object_is_type(item, json_type_object)
            || json_object_object_length(item) != 4
            || !note_id || !se_internal_markdown_note_id(note_id)
            || (previous_note_id && strcmp(previous_note_id, note_id) >= 0)
            || !valid_sha256(base_hash)
            || json_size(item, "baseBytes", SE_DOCUMENT_LIMIT, &base_bytes) != 0
            || !json_object_object_get_ex(item, "operations", &operations)
            || !json_object_is_type(operations, json_type_array)
            || json_object_array_length(operations) == 0
            || json_object_array_length(operations) > SE_MAX_OPERATIONS
            || json_object_array_length(operations)
               > SE_MAX_OPERATIONS - plan->replacement_count) {
            json_object_put(root);
            se_backlink_plan_free(plan);
            set_error(error, error_size,
                      "backlink rewrite file entry is invalid or non-canonical");
            return SE_SAVE_ERROR;
        }
        se_backlink_file *file = &plan->files[i];
        file->note_id = strdup(note_id);
        memcpy(file->base_sha256, base_hash, SE_HASH_HEX_SIZE);
        file->base_bytes = base_bytes;
        file->operation_count = json_object_array_length(operations);
        file->operations = calloc(file->operation_count,
                                  sizeof(*file->operations));
        if (!file->note_id || !file->operations
            || add_bounded(&aggregate, base_bytes) != 0) {
            json_object_put(root);
            se_backlink_plan_free(plan);
            set_error(error, error_size,
                      "backlink rewrite plan exceeds aggregate bound");
            return SE_SAVE_ERROR;
        }
        previous_note_id = file->note_id;
        size_t previous_end = 0;
        for (size_t j = 0; j < file->operation_count; j++) {
            json_object *operation = json_object_array_get_idx(operations, j);
            size_t start = 0, end = 0, before_size = 0, text_size = 0;
            const char *before = operation
                ? json_string(operation, "before", SE_DOCUMENT_LIMIT, &before_size)
                : NULL;
            const char *text = operation
                ? json_string(operation, "text", SE_DOCUMENT_LIMIT, &text_size)
                : NULL;
            if (!operation || !json_object_is_type(operation, json_type_object)
                || json_object_object_length(operation) != 4
                || json_size(operation, "startByte", base_bytes, &start) != 0
                || json_size(operation, "endByte", base_bytes, &end) != 0
                || start >= end || (j > 0 && start < previous_end)
                || !before || before_size != end - start || !text
                || (before_size == text_size
                    && memcmp(before, text, before_size) == 0)
                || add_bounded(&aggregate, before_size) != 0
                || add_bounded(&aggregate, text_size) != 0) {
                json_object_put(root);
                se_backlink_plan_free(plan);
                set_error(error, error_size,
                          "backlink rewrite operation is invalid or exceeds bound");
                return SE_SAVE_ERROR;
            }
            se_backlink_operation *parsed = &file->operations[j];
            parsed->start = start;
            parsed->end = end;
            parsed->before = copy_bytes(before, before_size);
            parsed->before_size = before_size;
            parsed->text = copy_bytes(text, text_size);
            parsed->text_size = text_size;
            if ((before_size && !parsed->before) || (text_size && !parsed->text)) {
                json_object_put(root);
                se_backlink_plan_free(plan);
                set_error(error, error_size,
                          "cannot allocate backlink rewrite operation");
                return SE_SAVE_ERROR;
            }
            previous_end = end;
        }
        plan->replacement_count += file->operation_count;
    }
    json_object_put(root);
    return SE_SAVE_OK;
}

static void runtime_init(transaction_file *file) {
    memset(file, 0, sizeof(*file));
    file->directory = -1;
    file->source_file = -1;
}

static void runtime_close(transaction_file *file) {
    if (file->source_file >= 0) close(file->source_file);
    if (file->directory >= 0) close(file->directory);
    free(file->name);
    free(file->base_data);
    free(file->result_data);
    runtime_init(file);
}

static int build_result(se_backlink_file *plan_file, transaction_file *runtime,
                        char *error, size_t error_size) {
    size_t removed = 0, inserted = 0;
    for (size_t i = 0; i < plan_file->operation_count; i++) {
        se_backlink_operation *operation = &plan_file->operations[i];
        if (runtime->base_status.st_size < 0
            || operation->end > (size_t)runtime->base_status.st_size
            || operation->start > operation->end
            || !se_utf8_boundary(runtime->base_data,
                                 (size_t)runtime->base_status.st_size,
                                 operation->start)
            || !se_utf8_boundary(runtime->base_data,
                                 (size_t)runtime->base_status.st_size,
                                 operation->end)
            || operation->before_size != operation->end - operation->start
            || memcmp(runtime->base_data + operation->start,
                      operation->before, operation->before_size) != 0
            || operation->before_size > SIZE_MAX - removed
            || operation->text_size > SIZE_MAX - inserted) {
            set_error(error, error_size,
                      "conflict: backlink source range or preimage changed");
            return SE_SAVE_CONFLICT;
        }
        removed += operation->before_size;
        inserted += operation->text_size;
    }
    size_t base_size = (size_t)runtime->base_status.st_size;
    if (removed > base_size || inserted > SE_DOCUMENT_LIMIT
        || base_size - removed > SE_DOCUMENT_LIMIT - inserted) {
        set_error(error, error_size,
                  "backlink rewrite result exceeds document bound");
        return SE_SAVE_ERROR;
    }
    size_t result_size = base_size - removed + inserted;
    unsigned char *result = malloc(result_size + 1U);
    if (!result) {
        set_error(error, error_size, "cannot allocate backlink rewrite result");
        return SE_SAVE_ERROR;
    }
    size_t source_offset = 0, result_offset = 0;
    for (size_t i = 0; i < plan_file->operation_count; i++) {
        const se_backlink_operation *operation = &plan_file->operations[i];
        size_t unchanged = operation->start - source_offset;
        memcpy(result + result_offset, runtime->base_data + source_offset, unchanged);
        result_offset += unchanged;
        if (operation->text_size) {
            memcpy(result + result_offset, operation->text, operation->text_size);
            result_offset += operation->text_size;
        }
        source_offset = operation->end;
    }
    memcpy(result + result_offset, runtime->base_data + source_offset,
           base_size - source_offset);
    result_offset += base_size - source_offset;
    result[result_offset] = '\0';
    if (result_offset != result_size || !se_utf8_valid(result, result_size)
        || se_sha256(result, result_size, plan_file->result_sha256) != 0
        || strcmp(plan_file->result_sha256, plan_file->base_sha256) == 0) {
        free(result);
        set_error(error, error_size,
                  "backlink rewrite result is invalid or unchanged");
        return SE_SAVE_ERROR;
    }
    plan_file->result_bytes = result_size;
    runtime->result_data = result;
    return SE_SAVE_OK;
}

static int verify_named(const transaction_file *runtime, const char *name,
                        const unsigned char *expected_data, size_t expected_size,
                        const char *expected_hash, const struct stat *identity,
                        mode_t expected_mode) {
    int file = -1;
    struct stat status;
    unsigned char *data = NULL;
    size_t size = 0;
    char ignored[128] = {0};
    int valid = se_internal_open_regular_at(runtime->directory, name,
                    SE_DOCUMENT_LIMIT, &file, &status,
                    ignored, sizeof(ignored)) == 0
        && (!identity || (status.st_dev == identity->st_dev
                          && status.st_ino == identity->st_ino))
        && (status.st_mode & 07777) == (expected_mode & 07777)
        && se_internal_read_fd_all(file, &status, SE_DOCUMENT_LIMIT,
                                   &data, &size, ignored, sizeof(ignored)) == 0;
    char hash[SE_HASH_HEX_SIZE];
    valid = valid && size == expected_size
        && (expected_size == 0 || memcmp(data, expected_data, expected_size) == 0)
        && se_sha256(data, size, hash) == 0 && strcmp(hash, expected_hash) == 0;
    free(data);
    if (file >= 0) close(file);
    return valid;
}

static int verify_base(const char *vault_path, const se_backlink_file *plan_file,
                       const transaction_file *runtime) {
    return se_internal_owned_safe_directory(runtime->directory)
        && se_internal_note_parent_matches_path(vault_path, plan_file->note_id,
                                                runtime->directory)
        && verify_named(runtime, runtime->name, runtime->base_data,
                        plan_file->base_bytes, plan_file->base_sha256,
                        &runtime->base_status, runtime->base_status.st_mode);
}

static int verify_exchange(const char *vault_path,
                           const se_backlink_file *plan_file,
                           const transaction_file *runtime) {
    return se_internal_owned_safe_directory(runtime->directory)
        && se_internal_note_parent_matches_path(vault_path, plan_file->note_id,
                                                runtime->directory)
        && verify_named(runtime, runtime->temporary, runtime->base_data,
                        plan_file->base_bytes, plan_file->base_sha256,
                        &runtime->base_status, runtime->base_status.st_mode)
        && verify_named(runtime, runtime->name, runtime->result_data,
                        plan_file->result_bytes, plan_file->result_sha256,
                        NULL, runtime->base_status.st_mode);
}

static int prepare_temporary(const se_backlink_file *plan_file,
                             transaction_file *runtime,
                             char *error, size_t error_size) {
    int temporary = se_internal_create_temporary(runtime->directory,
                                                  runtime->temporary,
                                                  error, error_size);
    if (temporary < 0) return -1;
    runtime->temporary_exists = 1;
    int failed = 0;
    if (se_internal_write_all(temporary, runtime->result_data,
                              plan_file->result_bytes) != 0
        || fchmod(temporary, runtime->base_status.st_mode & 0777) != 0
        || se_internal_copy_xattrs(runtime->source_file, temporary,
                                   error, error_size) != 0
        || fsync(temporary) != 0) failed = errno ? errno : EIO;
    if (close(temporary) != 0 && !failed) failed = errno ? errno : EIO;
    if (failed) {
        (void)unlinkat(runtime->directory, runtime->temporary, 0);
        runtime->temporary_exists = 0;
        errno = failed;
        if (!error || error_size == 0 || !error[0])
            set_error(error, error_size,
                      "cannot prepare backlink transaction preimage");
        return -1;
    }
    return 0;
}

static int rollback_files(const char *vault_path, se_backlink_plan *plan,
                          transaction_file *runtime) {
    int failed = 0;
    for (size_t offset = plan->file_count; offset > 0; offset--) {
        size_t i = offset - 1U;
        if (!runtime[i].exchanged) continue;
        if (!verify_exchange(vault_path, &plan->files[i], &runtime[i])
            || se_internal_exchange_names(runtime[i].directory,
                                          runtime[i].temporary,
                                          runtime[i].name) != 0
            || !verify_base(vault_path, &plan->files[i], &runtime[i])) {
            failed = 1;
            continue;
        }
        runtime[i].exchanged = 0;
    }
    for (size_t i = 0; i < plan->file_count; i++) {
        if (!runtime[i].temporary_exists || runtime[i].exchanged) continue;
        if (unlinkat(runtime[i].directory, runtime[i].temporary, 0) != 0)
            failed = 1;
        else runtime[i].temporary_exists = 0;
    }
    for (size_t i = 0; i < plan->file_count; i++)
        if (fsync(runtime[i].directory) != 0) failed = 1;
    return failed ? -1 : 0;
}

static void remove_unexchanged_temporaries(se_backlink_plan *plan,
                                            transaction_file *runtime) {
    for (size_t i = 0; i < plan->file_count; i++) {
        if (runtime[i].temporary_exists && !runtime[i].exchanged) {
            (void)unlinkat(runtime[i].directory, runtime[i].temporary, 0);
            runtime[i].temporary_exists = 0;
        }
    }
}

int se_backlink_rewrite(const char *vault_path, se_backlink_plan *plan,
                        int write_source, char *error, size_t error_size) {
    if (!plan || !plan->files || plan->file_count == 0
        || (write_source != 0 && write_source != 1)) {
        set_error(error, error_size, "backlink rewrite request is invalid");
        return SE_SAVE_ERROR;
    }
    plan->wrote = 0;
    int vault = -1;
    if (se_internal_open_directory_path(vault_path, &vault,
                                        error, error_size) != 0)
        return SE_SAVE_ERROR;
    if (flock(vault, LOCK_EX | LOCK_NB) != 0) {
        int saved = errno;
        close(vault);
        if (saved == EWOULDBLOCK || saved == EAGAIN) {
            set_error(error, error_size,
                      "conflict: another backlink transaction owns the vault");
            return SE_SAVE_CONFLICT;
        }
        errno = saved;
        set_error(error, error_size,
                  "cannot acquire the backlink transaction vault lock");
        return SE_SAVE_ERROR;
    }
    transaction_file *runtime = calloc(plan->file_count, sizeof(*runtime));
    if (!runtime) {
        close(vault);
        set_error(error, error_size,
                  "cannot allocate bounded backlink transaction");
        return SE_SAVE_ERROR;
    }
    for (size_t i = 0; i < plan->file_count; i++) runtime_init(&runtime[i]);
    int outcome = SE_SAVE_ERROR;
    int visible_commit_complete = 0;
    size_t aggregate_result = 0;

    for (size_t i = 0; i < plan->file_count; i++) {
        se_backlink_file *plan_file = &plan->files[i];
        transaction_file *file = &runtime[i];
        if (se_internal_open_note_parent(vault, plan_file->note_id,
                                         &file->directory, &file->name,
                                         error, error_size) != 0
            || se_internal_open_regular_at(file->directory, file->name,
                                           SE_DOCUMENT_LIMIT,
                                           &file->source_file,
                                           &file->base_status,
                                           error, error_size) != 0) {
            set_error(error, error_size,
                      "conflict: backlink source is unavailable or unsafe");
            outcome = SE_SAVE_CONFLICT;
            goto cleanup;
        }
        size_t base_size = 0;
        if (se_internal_read_fd_all(file->source_file, &file->base_status,
                                    SE_DOCUMENT_LIMIT, &file->base_data,
                                    &base_size, error, error_size) != 0
            || base_size != plan_file->base_bytes
            || !se_utf8_valid(file->base_data, base_size)) {
            set_error(error, error_size,
                      "conflict: backlink source changed while loading");
            outcome = SE_SAVE_CONFLICT;
            goto cleanup;
        }
        char hash[SE_HASH_HEX_SIZE];
        if (se_sha256(file->base_data, base_size, hash) != 0
            || strcmp(hash, plan_file->base_sha256) != 0
            || !se_internal_note_parent_matches_path(vault_path,
                    plan_file->note_id, file->directory)) {
            set_error(error, error_size,
                      "conflict: backlink source base or parent changed");
            outcome = SE_SAVE_CONFLICT;
            goto cleanup;
        }
        int built = build_result(plan_file, file, error, error_size);
        if (built != SE_SAVE_OK) {
            outcome = built;
            goto cleanup;
        }
        if (plan_file->result_bytes > SE_TRANSACTION_BYTES_LIMIT - aggregate_result) {
            set_error(error, error_size,
                      "backlink transaction result bytes exceed aggregate bound");
            goto cleanup;
        }
        aggregate_result += plan_file->result_bytes;
    }
    if (!write_source) {
        outcome = SE_SAVE_OK;
        goto cleanup;
    }

    for (size_t i = 0; i < plan->file_count; i++) {
        if (!verify_base(vault_path, &plan->files[i], &runtime[i])) {
            set_error(error, error_size,
                      "conflict: backlink source changed before staging");
            outcome = SE_SAVE_CONFLICT;
            goto cleanup;
        }
        if (prepare_temporary(&plan->files[i], &runtime[i],
                              error, error_size) != 0) goto cleanup;
    }
    for (size_t i = 0; i < plan->file_count; i++) {
        if (!verify_base(vault_path, &plan->files[i], &runtime[i])) {
            set_error(error, error_size,
                      "conflict: backlink source changed before publication");
            outcome = SE_SAVE_CONFLICT;
            goto cleanup;
        }
    }

    for (size_t i = 0; i < plan->file_count; i++) {
        if (se_internal_exchange_names(runtime[i].directory,
                                       runtime[i].temporary,
                                       runtime[i].name) != 0) {
            if (rollback_files(vault_path, plan, runtime) != 0)
                set_error(error, error_size,
                          "backlink transaction publication failed and rollback is uncertain");
            else
                set_error(error, error_size,
                          "backlink transaction publication failed and was rolled back");
            goto cleanup;
        }
        runtime[i].exchanged = 1;
        if (!verify_exchange(vault_path, &plan->files[i], &runtime[i])) {
            outcome = rollback_files(vault_path, plan, runtime) == 0
                ? SE_SAVE_CONFLICT : SE_SAVE_ERROR;
            set_error(error, error_size, outcome == SE_SAVE_CONFLICT
                ? "conflict: backlink source changed during publication; all files were rolled back"
                : "backlink transaction verification failed and rollback is uncertain");
            goto cleanup;
        }
    }
    for (size_t i = 0; i < plan->file_count; i++) {
        if (fsync(runtime[i].directory) != 0) {
            outcome = rollback_files(vault_path, plan, runtime) == 0
                ? SE_SAVE_ERROR : SE_SAVE_ERROR;
            set_error(error, error_size,
                      "backlink transaction directory sync failed; rollback was attempted");
            goto cleanup;
        }
    }
    for (size_t i = 0; i < plan->file_count; i++) {
        if (!verify_exchange(vault_path, &plan->files[i], &runtime[i])) {
            outcome = rollback_files(vault_path, plan, runtime) == 0
                ? SE_SAVE_CONFLICT : SE_SAVE_ERROR;
            set_error(error, error_size, outcome == SE_SAVE_CONFLICT
                ? "conflict: backlink postcondition changed; all files were rolled back"
                : "backlink postcondition changed and rollback is uncertain");
            goto cleanup;
        }
    }

    visible_commit_complete = 1;
    for (size_t i = 0; i < plan->file_count; i++) {
        if (unlinkat(runtime[i].directory, runtime[i].temporary, 0) != 0) {
            set_error(error, error_size,
                      "backlink transaction committed but preimage cleanup is uncertain");
            goto cleanup;
        }
        runtime[i].temporary_exists = 0;
        runtime[i].exchanged = 0;
    }
    for (size_t i = 0; i < plan->file_count; i++) {
        if (fsync(runtime[i].directory) != 0
            || !se_internal_note_parent_matches_path(vault_path,
                    plan->files[i].note_id, runtime[i].directory)
            || !verify_named(&runtime[i], runtime[i].name,
                    runtime[i].result_data, plan->files[i].result_bytes,
                    plan->files[i].result_sha256, NULL,
                    runtime[i].base_status.st_mode)) {
            set_error(error, error_size,
                      "backlink transaction committed but final verification is uncertain");
            goto cleanup;
        }
    }
    plan->wrote = 1;
    outcome = SE_SAVE_OK;

cleanup:
    if ((outcome != SE_SAVE_OK || !plan->wrote) && !visible_commit_complete) {
        int any_exchanged = 0;
        for (size_t i = 0; i < plan->file_count; i++)
            if (runtime[i].exchanged) any_exchanged = 1;
        if (any_exchanged) (void)rollback_files(vault_path, plan, runtime);
        else remove_unexchanged_temporaries(plan, runtime);
    }
    for (size_t i = 0; i < plan->file_count; i++) runtime_close(&runtime[i]);
    free(runtime);
    close(vault);
    return outcome;
}

static char *serialize(json_object *root, size_t *size_out) {
    if (!root) return NULL;
    const char *text = json_object_to_json_string_ext(
        root, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    size_t size = strlen(text);
    if (size > SE_OUTPUT_LIMIT) {
        json_object_put(root);
        return NULL;
    }
    char *copy = malloc(size + 1U);
    if (copy) {
        memcpy(copy, text, size + 1U);
        if (size_out) *size_out = size;
    }
    json_object_put(root);
    return copy;
}

char *se_backlink_json(const se_backlink_plan *plan, size_t *size_out) {
    if (!plan || !plan->source_note_id || !plan->destination_note_id
        || !valid_sha256(plan->plan_sha256) || plan->file_count == 0
        || plan->file_count > SE_MAX_TRANSACTION_FILES
        || plan->replacement_count == 0
        || plan->replacement_count > SE_MAX_OPERATIONS
        || (plan->wrote != 0 && plan->wrote != 1)) return NULL;
    json_object *root = json_object_new_object();
    json_object *results = json_object_new_array();
    if (!root || !results) {
        if (root) json_object_put(root);
        if (results) json_object_put(results);
        return NULL;
    }
    json_object_object_add(root, "schema",
        json_object_new_string("synapse.editor.backlink-rewrite/v1"));
    json_object_object_add(root, "sourceNoteId",
                           json_object_new_string(plan->source_note_id));
    json_object_object_add(root, "destinationNoteId",
                           json_object_new_string(plan->destination_note_id));
    json_object_object_add(root, "planSha256",
                           json_object_new_string(plan->plan_sha256));
    json_object_object_add(root, "files",
                           json_object_new_int64((int64_t)plan->file_count));
    json_object_object_add(root, "replacements",
                           json_object_new_int64((int64_t)plan->replacement_count));
    json_object_object_add(root, "wrote", json_object_new_boolean(plan->wrote));
    for (size_t i = 0; i < plan->file_count; i++) {
        const se_backlink_file *file = &plan->files[i];
        if (!file->note_id || !valid_sha256(file->base_sha256)
            || !valid_sha256(file->result_sha256)
            || file->result_bytes > SE_DOCUMENT_LIMIT) {
            json_object_put(results);
            json_object_put(root);
            return NULL;
        }
        json_object *item = json_object_new_object();
        if (!item) {
            json_object_put(results);
            json_object_put(root);
            return NULL;
        }
        json_object_object_add(item, "noteId", json_object_new_string(file->note_id));
        json_object_object_add(item, "baseSha256",
                               json_object_new_string(file->base_sha256));
        json_object_object_add(item, "resultSha256",
                               json_object_new_string(file->result_sha256));
        json_object_object_add(item, "baseBytes",
                               json_object_new_int64((int64_t)file->base_bytes));
        json_object_object_add(item, "resultBytes",
                               json_object_new_int64((int64_t)file->result_bytes));
        json_object_object_add(item, "replacements",
                               json_object_new_int64((int64_t)file->operation_count));
        json_object_array_add(results, item);
    }
    json_object_object_add(root, "results", results);
    return serialize(root, size_out);
}
