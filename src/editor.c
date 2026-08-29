// SPDX-License-Identifier: GPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L

#include "editor_internal.h"

#include <errno.h>
#include <openssl/evp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void set_error(char *error, size_t size, const char *format, ...) {
    if (!error || size == 0) return;
    va_list arguments;
    va_start(arguments, format);
    (void)vsnprintf(error, size, format, arguments);
    va_end(arguments);
}

int se_utf8_valid(const unsigned char *data, size_t size) {
    if (!data && size) return 0;
    size_t i = 0;
    while (i < size) {
        unsigned char ch = data[i++];
        if (ch < 0x80U) {
            if (ch == 0) return 0;
            continue;
        }
        unsigned length;
        uint32_t code;
        if ((ch & 0xe0U) == 0xc0U) {
            length = 2; code = ch & 0x1fU;
            if (code < 2U) return 0;
        } else if ((ch & 0xf0U) == 0xe0U) {
            length = 3; code = ch & 0x0fU;
        } else if ((ch & 0xf8U) == 0xf0U) {
            length = 4; code = ch & 0x07U;
        } else return 0;
        if (i + length - 1U > size) return 0;
        for (unsigned j = 1; j < length; j++) {
            unsigned char next = data[i++];
            if ((next & 0xc0U) != 0x80U) return 0;
            code = (code << 6) | (next & 0x3fU);
        }
        if ((length == 3 && code < 0x800U)
            || (length == 4 && code < 0x10000U)
            || code > 0x10ffffU || (code >= 0xd800U && code <= 0xdfffU))
            return 0;
    }
    return 1;
}

int se_utf8_boundary(const unsigned char *data, size_t size, size_t offset) {
    if (offset > size) return 0;
    if (offset == 0 || offset == size) return 1;
    return (data[offset] & 0xc0U) != 0x80U;
}

int se_sha256(const void *data, size_t size, char output[SE_HASH_HEX_SIZE]) {
    if ((!data && size) || !output) { errno = EINVAL; return -1; }
    EVP_MD_CTX *context = EVP_MD_CTX_new();
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digest_size = 0;
    int valid = context && EVP_DigestInit_ex(context, EVP_sha256(), NULL) == 1
                && EVP_DigestUpdate(context, data, size) == 1
                && EVP_DigestFinal_ex(context, digest, &digest_size) == 1;
    if (context) EVP_MD_CTX_free(context);
    if (!valid || digest_size != 32U) { errno = EIO; return -1; }
    for (unsigned i = 0; i < digest_size; i++)
        (void)snprintf(output + i * 2U, 3U, "%02x", digest[i]);
    output[64] = '\0';
    return 0;
}

void se_document_init(se_document *document) {
    if (!document) return;
    memset(document, 0, sizeof(*document));
    document->directory_fd = -1;
}

static void change_free(se_change *change) {
    if (!change) return;
    free(change->removed);
    free(change->inserted);
    memset(change, 0, sizeof(*change));
}

static size_t change_bytes(const se_change *change) {
    return change->removed_size + change->inserted_size;
}

static void stack_free(se_change *stack, size_t count) {
    for (size_t i = 0; i < count; i++) change_free(&stack[i]);
    free(stack);
}

void se_document_free(se_document *document) {
    if (!document) return;
    free(document->data);
    free(document->name);
    stack_free(document->undo, document->undo_count);
    stack_free(document->redo, document->redo_count);
    if (document->directory_fd >= 0) close(document->directory_fd);
    se_document_init(document);
}

static int grow_stack(se_change **stack, size_t *capacity, size_t count) {
    if (count < *capacity) return 0;
    if (count >= SE_MAX_OPERATIONS) { errno = E2BIG; return -1; }
    size_t next = *capacity ? *capacity * 2U : 16U;
    if (next > SE_MAX_OPERATIONS) next = SE_MAX_OPERATIONS;
    if (next <= count || next > SIZE_MAX / sizeof(**stack)) {
        errno = EOVERFLOW;
        return -1;
    }
    se_change *grown = realloc(*stack, next * sizeof(*grown));
    if (!grown) return -1;
    memset(grown + *capacity, 0, (next - *capacity) * sizeof(*grown));
    *stack = grown;
    *capacity = next;
    return 0;
}

static unsigned char *copy_bytes(const unsigned char *data, size_t size) {
    if (size == 0) return NULL;
    unsigned char *copy = malloc(size);
    if (copy) memcpy(copy, data, size);
    return copy;
}

static int buffer_replace(se_document *document, size_t start, size_t end,
                          const unsigned char *text, size_t text_size) {
    if (start > end || end > document->size) { errno = EINVAL; return -1; }
    size_t removed = end - start;
    if (text_size > SE_DOCUMENT_LIMIT
        || document->size - removed > SE_DOCUMENT_LIMIT - text_size) {
        errno = EFBIG;
        return -1;
    }
    size_t result_size = document->size - removed + text_size;
    if (result_size + 1U > document->capacity) {
        size_t capacity = document->capacity ? document->capacity : 4096U;
        while (capacity < result_size + 1U) {
            size_t next = capacity > SE_DOCUMENT_LIMIT / 2U
                          ? SE_DOCUMENT_LIMIT + 1U : capacity * 2U;
            if (next <= capacity) { errno = EOVERFLOW; return -1; }
            capacity = next;
        }
        unsigned char *grown = realloc(document->data, capacity);
        if (!grown) return -1;
        document->data = grown;
        document->capacity = capacity;
    }
    size_t tail = document->size - end;
    memmove(document->data + start + text_size, document->data + end, tail);
    if (text_size) memcpy(document->data + start, text, text_size);
    document->size = result_size;
    document->data[result_size] = '\0';
    return 0;
}

static void clear_redo(se_document *document) {
    for (size_t i = 0; i < document->redo_count; i++) {
        size_t bytes = change_bytes(&document->redo[i]);
        if (bytes <= document->history_bytes) document->history_bytes -= bytes;
        else document->history_bytes = 0;
        change_free(&document->redo[i]);
    }
    document->redo_count = 0;
}

int se_document_replace(se_document *document, size_t start, size_t end,
                        const unsigned char *text, size_t text_size,
                        char *error, size_t error_size) {
    if (!document || !document->data || start > end || end > document->size
        || (!text && text_size)) {
        set_error(error, error_size, "replace range is outside the source buffer");
        return -1;
    }
    if (!se_utf8_boundary(document->data, document->size, start)
        || !se_utf8_boundary(document->data, document->size, end)) {
        set_error(error, error_size, "replace range splits a UTF-8 code point");
        return -1;
    }
    if (!se_utf8_valid(text, text_size)) {
        set_error(error, error_size, "replacement text is not bounded UTF-8");
        return -1;
    }
    size_t removed_size = end - start;
    if (removed_size > SIZE_MAX - text_size) {
        set_error(error, error_size, "edit history size overflows");
        return -1;
    }
    size_t new_history = removed_size + text_size;
    size_t redo_bytes = 0;
    for (size_t i = 0; i < document->redo_count; i++) {
        size_t bytes = change_bytes(&document->redo[i]);
        if (bytes > SIZE_MAX - redo_bytes) {
            set_error(error, error_size, "redo history size overflows");
            return -1;
        }
        redo_bytes += bytes;
    }
    if (redo_bytes > document->history_bytes
        || document->history_bytes - redo_bytes > SE_HISTORY_LIMIT - new_history
        || document->undo_count >= SE_MAX_OPERATIONS) {
        set_error(error, error_size, "edit history exceeds bounded capacity");
        return -1;
    }
    se_change change = {
        .start = start,
        .removed = copy_bytes(document->data + start, removed_size),
        .removed_size = removed_size,
        .inserted = copy_bytes(text, text_size),
        .inserted_size = text_size
    };
    if ((removed_size && !change.removed) || (text_size && !change.inserted)) {
        change_free(&change);
        set_error(error, error_size, "cannot allocate edit history");
        return -1;
    }
    if (grow_stack(&document->undo, &document->undo_capacity,
                   document->undo_count) != 0
        || buffer_replace(document, start, end, text, text_size) != 0) {
        change_free(&change);
        set_error(error, error_size, errno == EFBIG
                  ? "edited document exceeds 16 MiB"
                  : "cannot apply bounded replacement");
        return -1;
    }
    clear_redo(document);
    document->undo[document->undo_count++] = change;
    document->history_bytes += new_history;
    return 0;
}

int se_document_undo(se_document *document, char *error, size_t error_size) {
    if (!document || document->undo_count == 0) {
        set_error(error, error_size, "undo history is empty");
        return -1;
    }
    se_change *change = &document->undo[document->undo_count - 1U];
    if (change->start > document->size
        || change->inserted_size > document->size - change->start
        || (change->inserted_size
            && memcmp(document->data + change->start, change->inserted,
                      change->inserted_size) != 0)) {
        set_error(error, error_size, "undo history no longer matches the source buffer");
        return -1;
    }
    if (grow_stack(&document->redo, &document->redo_capacity,
                   document->redo_count) != 0
        || buffer_replace(document, change->start,
                          change->start + change->inserted_size,
                          change->removed, change->removed_size) != 0) {
        set_error(error, error_size, "cannot apply bounded undo");
        return -1;
    }
    document->redo[document->redo_count++] = *change;
    memset(change, 0, sizeof(*change));
    document->undo_count--;
    return 0;
}

int se_document_redo(se_document *document, char *error, size_t error_size) {
    if (!document || document->redo_count == 0) {
        set_error(error, error_size, "redo history is empty");
        return -1;
    }
    se_change *change = &document->redo[document->redo_count - 1U];
    if (change->start > document->size
        || change->removed_size > document->size - change->start
        || (change->removed_size
            && memcmp(document->data + change->start, change->removed,
                      change->removed_size) != 0)) {
        set_error(error, error_size, "redo history no longer matches the source buffer");
        return -1;
    }
    if (grow_stack(&document->undo, &document->undo_capacity,
                   document->undo_count) != 0
        || buffer_replace(document, change->start,
                          change->start + change->removed_size,
                          change->inserted, change->inserted_size) != 0) {
        set_error(error, error_size, "cannot apply bounded redo");
        return -1;
    }
    document->undo[document->undo_count++] = *change;
    memset(change, 0, sizeof(*change));
    document->redo_count--;
    return 0;
}

int se_document_sha256(const se_document *document,
                       char output[SE_HASH_HEX_SIZE]) {
    if (!document || !document->data) { errno = EINVAL; return -1; }
    return se_sha256(document->data, document->size, output);
}

int se_document_changed(const se_document *document) {
    if (!document || document->size != document->base_size) return 1;
    char hash[SE_HASH_HEX_SIZE];
    return se_document_sha256(document, hash) != 0
           || strcmp(hash, document->base_sha256) != 0;
}
