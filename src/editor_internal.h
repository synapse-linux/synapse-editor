// SPDX-License-Identifier: MIT
#ifndef SYNAPSE_EDITOR_INTERNAL_H
#define SYNAPSE_EDITOR_INTERNAL_H

#include <stddef.h>
#include <sys/stat.h>
#include <sys/types.h>

#define SE_VERSION "0.1.0-alpha.5"
#define SE_PATH_LIMIT 4096U
#define SE_DOCUMENT_LIMIT (16U * 1024U * 1024U)
#define SE_ATTACHMENT_LIMIT (64U * 1024U * 1024U)
#define SE_PLAN_LIMIT (8U * 1024U * 1024U)
#define SE_OUTPUT_LIMIT (64U * 1024U * 1024U)
#define SE_HISTORY_LIMIT (64U * 1024U * 1024U)
#define SE_MAX_OPERATIONS 4096U
#define SE_MAX_TRANSACTION_FILES 1024U
#define SE_TRANSACTION_BYTES_LIMIT (64U * 1024U * 1024U)
#define SE_MAX_XATTR_NAMES (64U * 1024U)
#define SE_MAX_XATTR_BYTES (1024U * 1024U)
#define SE_HASH_HEX_SIZE 65U
#define SE_MAX_PATH_DEPTH 64U
#define SE_WATCH_TIMEOUT_MAX_MS 30000

#define SE_SAVE_OK 0
#define SE_SAVE_CONFLICT 1
#define SE_SAVE_ERROR (-1)

#define SE_ATTACHMENT_COLLISION_FAIL 0
#define SE_ATTACHMENT_COLLISION_DEDUPLICATE 1

typedef struct {
    size_t start;
    unsigned char *removed;
    size_t removed_size;
    unsigned char *inserted;
    size_t inserted_size;
} se_change;

typedef struct {
    unsigned char *data;
    size_t size;
    size_t capacity;
    char base_sha256[SE_HASH_HEX_SIZE];
    size_t base_size;
    int directory_fd;
    char *name;
    dev_t base_device;
    ino_t base_inode;
    se_change *undo;
    size_t undo_count;
    size_t undo_capacity;
    se_change *redo;
    size_t redo_count;
    size_t redo_capacity;
    size_t history_bytes;
} se_document;

typedef struct {
    char base_sha256[SE_HASH_HEX_SIZE];
    size_t base_bytes;
    size_t operations;
    size_t replacements;
    size_t undos;
    size_t redos;
} se_plan_stats;

typedef struct {
    char *note_id;
    char source_sha256[SE_HASH_HEX_SIZE];
    size_t source_bytes;
    mode_t mode;
    int created;
} se_create_result;

typedef struct {
    char *source_note_id;
    char *destination_note_id;
    char source_sha256[SE_HASH_HEX_SIZE];
    size_t source_bytes;
    int renamed;
} se_rename_result;

typedef struct {
    char *attachment_id;
    char source_sha256[SE_HASH_HEX_SIZE];
    size_t source_bytes;
    mode_t mode;
    int collision;
    int imported;
    int deduplicated;
} se_attachment_result;

typedef struct {
    size_t start;
    size_t end;
    unsigned char *before;
    size_t before_size;
    unsigned char *text;
    size_t text_size;
} se_backlink_operation;

typedef struct {
    char *note_id;
    char base_sha256[SE_HASH_HEX_SIZE];
    size_t base_bytes;
    se_backlink_operation *operations;
    size_t operation_count;
    char result_sha256[SE_HASH_HEX_SIZE];
    size_t result_bytes;
} se_backlink_file;

typedef struct {
    char *source_note_id;
    char *destination_note_id;
    char plan_sha256[SE_HASH_HEX_SIZE];
    se_backlink_file *files;
    size_t file_count;
    size_t replacement_count;
    int wrote;
} se_backlink_plan;

void se_document_init(se_document *document);
void se_document_free(se_document *document);
int se_document_open(se_document *document, const char *path,
                     char *error, size_t error_size);
int se_document_replace(se_document *document, size_t start, size_t end,
                        const unsigned char *text, size_t text_size,
                        char *error, size_t error_size);
int se_document_undo(se_document *document, char *error, size_t error_size);
int se_document_redo(se_document *document, char *error, size_t error_size);
int se_document_save(se_document *document, int *wrote,
                     char *error, size_t error_size);
int se_document_watch(se_document *document, int timeout_ms, int *changed,
                      char *error, size_t error_size);
int se_note_create(const char *vault_path, const char *note_id,
                   const unsigned char *content, size_t content_size,
                   int write_source, se_create_result *result,
                   char *error, size_t error_size);
void se_create_result_free(se_create_result *result);
int se_note_rename(const char *vault_path, const char *source_note_id,
                   const char *destination_note_id, const char *base_sha256,
                   int write_source, se_rename_result *result,
                   char *error, size_t error_size);
void se_rename_result_free(se_rename_result *result);
int se_attachment_import(const char *vault_path, const char *attachment_id,
                         const unsigned char *content, size_t content_size,
                         const char *expected_sha256, int collision,
                         int write_source, se_attachment_result *result,
                         char *error, size_t error_size);
void se_attachment_result_free(se_attachment_result *result);
void se_backlink_plan_init(se_backlink_plan *plan);
void se_backlink_plan_free(se_backlink_plan *plan);
int se_backlink_plan_load(const char *path, se_backlink_plan *plan,
                          char *error, size_t error_size);
int se_backlink_rewrite(const char *vault_path, se_backlink_plan *plan,
                        int write_source, char *error, size_t error_size);
int se_document_changed(const se_document *document);
int se_document_sha256(const se_document *document,
                       char output[SE_HASH_HEX_SIZE]);

int se_utf8_valid(const unsigned char *data, size_t size);
int se_utf8_boundary(const unsigned char *data, size_t size, size_t offset);
int se_sha256(const void *data, size_t size, char output[SE_HASH_HEX_SIZE]);
int se_read_regular_path(const char *path, size_t limit,
                         unsigned char **data_out, size_t *size_out,
                         char *error, size_t error_size);

int se_apply_plan_file(se_document *document, const char *plan_path,
                       se_plan_stats *stats, char *error, size_t error_size);
char *se_document_json(const se_document *document, size_t *size_out);
char *se_result_json(const se_document *document, const se_plan_stats *stats,
                     int wrote, size_t *size_out);
char *se_watch_json(const char *base_sha256, int timeout_ms, int changed,
                    size_t *size_out);
char *se_create_json(const se_create_result *result, size_t *size_out);
char *se_rename_json(const se_rename_result *result, size_t *size_out);
char *se_attachment_json(const se_attachment_result *result, size_t *size_out);
char *se_backlink_json(const se_backlink_plan *plan, size_t *size_out);

int se_internal_markdown_note_id(const char *value);
int se_internal_open_directory_path(const char *path, int *directory_out,
                                    char *error, size_t error_size);
int se_internal_open_note_parent(int vault, const char *note_id,
                                 int *directory_out, char **name_out,
                                 char *error, size_t error_size);
int se_internal_note_parent_matches_path(const char *vault_path,
                                         const char *note_id, int expected);
int se_internal_owned_safe_directory(int directory);
int se_internal_open_regular_at(int directory, const char *name, size_t limit,
                                int *file_out, struct stat *status_out,
                                char *error, size_t error_size);
int se_internal_read_fd_all(int file, const struct stat *initial, size_t limit,
                            unsigned char **data_out, size_t *size_out,
                            char *error, size_t error_size);
int se_internal_copy_xattrs(int source, int destination,
                            char *error, size_t error_size);
int se_internal_create_temporary(int directory, char name[96],
                                 char *error, size_t error_size);
int se_internal_write_all(int file, const unsigned char *data, size_t size);
int se_internal_exchange_names(int directory, const char *left,
                               const char *right);

#endif
