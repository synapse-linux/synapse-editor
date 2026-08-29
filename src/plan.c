// SPDX-License-Identifier: GPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L

#include "editor_internal.h"

#include <json-c/json.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_error(char *error, size_t size, const char *format, ...) {
    if (!error || size == 0) return;
    va_list arguments;
    va_start(arguments, format);
    (void)vsnprintf(error, size, format, arguments);
    va_end(arguments);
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
    if (!text || size > limit
        || !se_utf8_valid((const unsigned char *)text, size)) return NULL;
    if (size_out) *size_out = size;
    return text;
}

static int json_size(json_object *owner, const char *key, size_t maximum,
                     size_t *value_out) {
    json_object *value = NULL;
    if (!json_object_object_get_ex(owner, key, &value)
        || !json_object_is_type(value, json_type_int)) return -1;
    int64_t number = json_object_get_int64(value);
    if (number < 0 || (uint64_t)number > maximum) return -1;
    *value_out = (size_t)number;
    return 0;
}

static int valid_sha256(const char *value) {
    if (!value || strlen(value) != 64U) return 0;
    for (size_t i = 0; i < 64U; i++)
        if (!((value[i] >= '0' && value[i] <= '9')
              || (value[i] >= 'a' && value[i] <= 'f'))) return 0;
    return 1;
}

int se_apply_plan_file(se_document *document, const char *plan_path,
                       se_plan_stats *stats, char *error, size_t error_size) {
    if (!document || !document->data || !stats) {
        set_error(error, error_size, "editor plan request is invalid");
        return SE_SAVE_ERROR;
    }
    memset(stats, 0, sizeof(*stats));
    memcpy(stats->base_sha256, document->base_sha256, SE_HASH_HEX_SIZE);
    stats->base_bytes = document->base_size;
    unsigned char *data = NULL;
    size_t size = 0;
    if (se_read_regular_path(plan_path, SE_PLAN_LIMIT, &data, &size,
                             error, error_size) != 0) return SE_SAVE_ERROR;
    if (!se_utf8_valid(data, size)) {
        free(data);
        set_error(error, error_size, "editor plan is not valid non-NUL UTF-8");
        return SE_SAVE_ERROR;
    }
    json_object *root = parse_json_exact(data, size);
    free(data);
    if (!root || json_object_object_length(root) != 3) {
        if (root) json_object_put(root);
        set_error(error, error_size, "editor plan is not exact bounded JSON");
        return SE_SAVE_ERROR;
    }
    const char *schema = json_string(root, "schema", 128U, NULL);
    const char *base_hash = json_string(root, "baseSha256", 64U, NULL);
    json_object *operations = NULL;
    if (!schema || strcmp(schema, "synapse.editor.plan/v1") != 0
        || !valid_sha256(base_hash)
        || !json_object_object_get_ex(root, "operations", &operations)
        || !json_object_is_type(operations, json_type_array)
        || json_object_array_length(operations) > SE_MAX_OPERATIONS) {
        json_object_put(root);
        set_error(error, error_size, "editor plan contract is invalid or unsupported");
        return SE_SAVE_ERROR;
    }
    if (strcmp(base_hash, document->base_sha256) != 0) {
        json_object_put(root);
        set_error(error, error_size, "conflict: plan base SHA-256 does not match source");
        return SE_SAVE_CONFLICT;
    }
    size_t count = json_object_array_length(operations);
    for (size_t i = 0; i < count; i++) {
        json_object *operation = json_object_array_get_idx(operations, i);
        const char *name = operation ? json_string(operation, "op", 16U, NULL) : NULL;
        if (!name || !json_object_is_type(operation, json_type_object)) {
            json_object_put(root);
            set_error(error, error_size, "editor operation is invalid");
            return SE_SAVE_ERROR;
        }
        int result = -1;
        if (strcmp(name, "replace") == 0
            && json_object_object_length(operation) == 4) {
            size_t start = 0, end = 0, text_size = 0;
            const char *text = json_string(operation, "text", SE_DOCUMENT_LIMIT,
                                           &text_size);
            if (text
                && json_size(operation, "startByte", SE_DOCUMENT_LIMIT, &start) == 0
                && json_size(operation, "endByte", SE_DOCUMENT_LIMIT, &end) == 0) {
                result = se_document_replace(document, start, end,
                                             (const unsigned char *)text, text_size,
                                             error, error_size);
            }
            if (result == 0) stats->replacements++;
        } else if (strcmp(name, "undo") == 0
                   && json_object_object_length(operation) == 1) {
            result = se_document_undo(document, error, error_size);
            if (result == 0) stats->undos++;
        } else if (strcmp(name, "redo") == 0
                   && json_object_object_length(operation) == 1) {
            result = se_document_redo(document, error, error_size);
            if (result == 0) stats->redos++;
        }
        if (result != 0) {
            json_object_put(root);
            if (!error || error_size == 0 || !error[0])
                set_error(error, error_size, "editor operation cannot be applied");
            return SE_SAVE_ERROR;
        }
        stats->operations++;
    }
    json_object_put(root);
    return SE_SAVE_OK;
}

static char *serialize(json_object *root, size_t *size_out) {
    if (!root) return NULL;
    const char *text = json_object_to_json_string_ext(
        root, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    size_t size = strlen(text);
    if (size > SE_OUTPUT_LIMIT) { json_object_put(root); return NULL; }
    char *copy = malloc(size + 1U);
    if (copy) {
        memcpy(copy, text, size + 1U);
        if (size_out) *size_out = size;
    }
    json_object_put(root);
    return copy;
}

static json_object *text_object(const unsigned char *data, size_t size) {
    if (size > INT32_MAX) return NULL;
    return json_object_new_string_len((const char *)data, (int)size);
}

char *se_document_json(const se_document *document, size_t *size_out) {
    if (!document || !document->data) return NULL;
    json_object *root = json_object_new_object();
    json_object *text = text_object(document->data, document->size);
    if (!root || !text) {
        if (root) json_object_put(root);
        if (text) json_object_put(text);
        return NULL;
    }
    char hash[SE_HASH_HEX_SIZE];
    if (se_document_sha256(document, hash) != 0) {
        json_object_put(root); json_object_put(text); return NULL;
    }
    json_object_object_add(root, "schema",
                           json_object_new_string("synapse.editor.document/v1"));
    json_object_object_add(root, "sourceSha256", json_object_new_string(hash));
    json_object_object_add(root, "sourceBytes",
                           json_object_new_int64((int64_t)document->size));
    json_object_object_add(root, "text", text);
    return serialize(root, size_out);
}

char *se_watch_json(const char *base_sha256, int timeout_ms, int changed,
                    size_t *size_out) {
    if (!valid_sha256(base_sha256) || timeout_ms < 0
        || timeout_ms > SE_WATCH_TIMEOUT_MAX_MS) return NULL;
    json_object *root = json_object_new_object();
    if (!root) return NULL;
    json_object_object_add(root, "schema",
                           json_object_new_string("synapse.editor.watch/v1"));
    json_object_object_add(root, "baseSha256",
                           json_object_new_string(base_sha256));
    json_object_object_add(root, "timeoutMs", json_object_new_int(timeout_ms));
    json_object_object_add(root, "changed", json_object_new_boolean(changed));
    return serialize(root, size_out);
}

char *se_create_json(const se_create_result *result, size_t *size_out) {
    if (!result || !result->note_id || !valid_sha256(result->source_sha256)
        || result->source_bytes > SE_DOCUMENT_LIMIT || result->mode != 0600
        || (result->created != 0 && result->created != 1)) return NULL;
    json_object *root = json_object_new_object();
    if (!root) return NULL;
    json_object_object_add(root, "schema",
                           json_object_new_string("synapse.editor.create/v1"));
    json_object_object_add(root, "noteId",
                           json_object_new_string(result->note_id));
    json_object_object_add(root, "sourceSha256",
                           json_object_new_string(result->source_sha256));
    json_object_object_add(root, "sourceBytes",
                           json_object_new_int64((int64_t)result->source_bytes));
    json_object_object_add(root, "mode",
                           json_object_new_int((int)result->mode));
    json_object_object_add(root, "created",
                           json_object_new_boolean(result->created));
    return serialize(root, size_out);
}

char *se_rename_json(const se_rename_result *result, size_t *size_out) {
    if (!result || !result->source_note_id || !result->destination_note_id
        || !valid_sha256(result->source_sha256)
        || result->source_bytes > SE_DOCUMENT_LIMIT
        || (result->renamed != 0 && result->renamed != 1)) return NULL;
    json_object *root = json_object_new_object();
    if (!root) return NULL;
    json_object_object_add(root, "schema",
                           json_object_new_string("synapse.editor.rename/v1"));
    json_object_object_add(root, "sourceNoteId",
                           json_object_new_string(result->source_note_id));
    json_object_object_add(root, "destinationNoteId",
                           json_object_new_string(result->destination_note_id));
    json_object_object_add(root, "sourceSha256",
                           json_object_new_string(result->source_sha256));
    json_object_object_add(root, "sourceBytes",
                           json_object_new_int64((int64_t)result->source_bytes));
    json_object_object_add(root, "renamed",
                           json_object_new_boolean(result->renamed));
    return serialize(root, size_out);
}

char *se_attachment_json(const se_attachment_result *result, size_t *size_out) {
    if (!result || !result->attachment_id
        || !valid_sha256(result->source_sha256)
        || result->source_bytes > SE_ATTACHMENT_LIMIT || result->mode != 0600
        || (result->collision != SE_ATTACHMENT_COLLISION_FAIL
            && result->collision != SE_ATTACHMENT_COLLISION_DEDUPLICATE)
        || (result->imported != 0 && result->imported != 1)
        || (result->deduplicated != 0 && result->deduplicated != 1)
        || (result->imported && result->deduplicated)) return NULL;
    json_object *root = json_object_new_object();
    if (!root) return NULL;
    json_object_object_add(root, "schema", json_object_new_string(
        "synapse.editor.attachment-import/v1"));
    json_object_object_add(root, "attachmentId",
                           json_object_new_string(result->attachment_id));
    json_object_object_add(root, "sourceSha256",
                           json_object_new_string(result->source_sha256));
    json_object_object_add(root, "sourceBytes",
                           json_object_new_int64((int64_t)result->source_bytes));
    json_object_object_add(root, "mode",
                           json_object_new_int((int)result->mode));
    json_object_object_add(root, "collision", json_object_new_string(
        result->collision == SE_ATTACHMENT_COLLISION_DEDUPLICATE
            ? "deduplicate" : "fail"));
    json_object_object_add(root, "imported",
                           json_object_new_boolean(result->imported));
    json_object_object_add(root, "deduplicated",
                           json_object_new_boolean(result->deduplicated));
    return serialize(root, size_out);
}

char *se_result_json(const se_document *document, const se_plan_stats *stats,
                     int wrote, size_t *size_out) {
    if (!document || !document->data || !stats) return NULL;
    char result_hash[SE_HASH_HEX_SIZE];
    if (se_document_sha256(document, result_hash) != 0) return NULL;
    int changed = document->size != stats->base_bytes
                  || strcmp(result_hash, stats->base_sha256) != 0;
    json_object *root = json_object_new_object();
    json_object *summary = json_object_new_object();
    json_object *text = text_object(document->data, document->size);
    if (!root || !summary || !text) {
        if (root) json_object_put(root);
        if (summary) json_object_put(summary);
        if (text) json_object_put(text);
        return NULL;
    }
    json_object_object_add(root, "schema",
                           json_object_new_string("synapse.editor.result/v1"));
    json_object_object_add(root, "baseSha256",
                           json_object_new_string(stats->base_sha256));
    json_object_object_add(root, "resultSha256", json_object_new_string(result_hash));
    json_object_object_add(root, "baseBytes",
                           json_object_new_int64((int64_t)stats->base_bytes));
    json_object_object_add(root, "resultBytes",
                           json_object_new_int64((int64_t)document->size));
    json_object_object_add(root, "changed", json_object_new_boolean(changed));
    json_object_object_add(root, "wrote", json_object_new_boolean(wrote));
    json_object_object_add(summary, "operations",
                           json_object_new_int64((int64_t)stats->operations));
    json_object_object_add(summary, "replacements",
                           json_object_new_int64((int64_t)stats->replacements));
    json_object_object_add(summary, "undos",
                           json_object_new_int64((int64_t)stats->undos));
    json_object_object_add(summary, "redos",
                           json_object_new_int64((int64_t)stats->redos));
    json_object_object_add(summary, "undoDepth",
                           json_object_new_int64((int64_t)document->undo_count));
    json_object_object_add(summary, "redoDepth",
                           json_object_new_int64((int64_t)document->redo_count));
    json_object_object_add(root, "summary", summary);
    json_object_object_add(root, "text", text);
    return serialize(root, size_out);
}
