// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "editor_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { OUTPUT_TEXT, OUTPUT_JSON } output_format;

static void usage(FILE *output) {
    fputs("Usage:\n"
          "  synapse-editor inspect FILE [--format text|json]\n"
          "  synapse-editor apply FILE --plan PLAN [--write] [--format text|json]\n"
          "  synapse-editor create VAULT NOTE_ID --content-file FILE [--write]\n"
          "                              [--format text|json]\n"
          "  synapse-editor rename VAULT SOURCE_ID DESTINATION_ID\n"
          "                              --base-sha256 HASH [--write]\n"
          "                              [--format text|json]\n"
          "  synapse-editor rewrite-backlinks VAULT --plan PLAN [--write]\n"
          "                              [--format text|json]\n"
          "  synapse-editor import-attachment VAULT ATTACHMENT_ID\n"
          "                              --source-file FILE\n"
          "                              [--source-sha256 HASH]\n"
          "                              --collision fail|deduplicate [--write]\n"
          "                              [--format text|json]\n"
          "  synapse-editor watch FILE --base-sha256 HASH [--timeout-ms 0..30000]\n"
          "                            [--format text|json]\n"
          "\n"
          "Lossless bounded UTF-8 source editing. Apply, create, rename,\n"
          "backlink rewrite and attachment import preview by default; mutation\n"
          "requires --write and verified authority.\n",
          output);
}

static int parse_format(const char *value, output_format *format) {
    if (strcmp(value, "text") == 0) *format = OUTPUT_TEXT;
    else if (strcmp(value, "json") == 0) *format = OUTPUT_JSON;
    else return -1;
    return 0;
}

static void write_json(char *json, size_t size) {
    fwrite(json, 1, size, stdout);
    fputc('\n', stdout);
    free(json);
}

static int command_inspect(int argc, char **argv) {
    if (argc < 3) return 2;
    output_format format = OUTPUT_TEXT;
    for (int i = 3; i < argc; i++) {
        if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) {
            if (parse_format(argv[++i], &format) != 0) return 2;
        } else return 2;
    }
    char error[512] = {0};
    se_document document; se_document_init(&document);
    if (se_document_open(&document, argv[2], error, sizeof(error)) != 0) {
        fprintf(stderr, "synapse-editor: %s\n",
                error[0] ? error : "cannot open source document");
        se_document_free(&document);
        return 1;
    }
    if (format == OUTPUT_JSON) {
        size_t size = 0;
        char *json = se_document_json(&document, &size);
        if (!json) { se_document_free(&document); return 1; }
        write_json(json, size);
    } else {
        printf("Editor document: %zu bytes, SHA-256 %s\n",
               document.size, document.base_sha256);
    }
    se_document_free(&document);
    return 0;
}

static int command_create(int argc, char **argv) {
    if (argc < 6) return 2;
    output_format format = OUTPUT_TEXT;
    const char *content_path = NULL;
    int write_source = 0;
    int format_seen = 0;
    for (int i = 4; i < argc; i++) {
        if (strcmp(argv[i], "--content-file") == 0 && i + 1 < argc
            && !content_path) {
            content_path = argv[++i];
        } else if (strcmp(argv[i], "--write") == 0 && !write_source) {
            write_source = 1;
        } else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc
                   && !format_seen) {
            if (parse_format(argv[++i], &format) != 0) return 2;
            format_seen = 1;
        } else return 2;
    }
    if (!content_path) return 2;
    char error[512] = {0};
    unsigned char *content = NULL;
    size_t content_size = 0;
    if (se_read_regular_path(content_path, SE_DOCUMENT_LIMIT,
                             &content, &content_size,
                             error, sizeof(error)) != 0) {
        fprintf(stderr, "synapse-editor: %s\n",
                error[0] ? error : "cannot read initial note content");
        free(content);
        return 1;
    }
    se_create_result result;
    int created = se_note_create(argv[2], argv[3], content, content_size,
                                 write_source, &result, error, sizeof(error));
    free(content);
    if (created != SE_SAVE_OK) {
        fprintf(stderr, "synapse-editor: %s\n",
                error[0] ? error : "cannot create note");
        se_create_result_free(&result);
        return created == SE_SAVE_CONFLICT ? 3 : 1;
    }
    if (format == OUTPUT_JSON) {
        size_t size = 0;
        char *json = se_create_json(&result, &size);
        if (!json) {
            se_create_result_free(&result);
            return 1;
        }
        write_json(json, size);
    } else {
        printf("Editor create: %s, %zu bytes, created %s, mode %04o\n",
               result.note_id, result.source_bytes,
               result.created ? "yes" : "no", (unsigned)result.mode);
    }
    se_create_result_free(&result);
    return 0;
}

static int valid_sha256(const char *value) {
    if (!value || strlen(value) != 64U) return 0;
    for (size_t i = 0; i < 64U; i++)
        if (!((value[i] >= '0' && value[i] <= '9')
              || (value[i] >= 'a' && value[i] <= 'f'))) return 0;
    return 1;
}

static int command_rename(int argc, char **argv) {
    if (argc < 7) return 2;
    output_format format = OUTPUT_TEXT;
    const char *base_hash = NULL;
    int write_source = 0;
    int format_seen = 0;
    for (int i = 5; i < argc; i++) {
        if (strcmp(argv[i], "--base-sha256") == 0 && i + 1 < argc
            && !base_hash) {
            base_hash = argv[++i];
        } else if (strcmp(argv[i], "--write") == 0 && !write_source) {
            write_source = 1;
        } else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc
                   && !format_seen) {
            if (parse_format(argv[++i], &format) != 0) return 2;
            format_seen = 1;
        } else return 2;
    }
    if (!valid_sha256(base_hash)) return 2;
    char error[512] = {0};
    se_rename_result result;
    int renamed = se_note_rename(argv[2], argv[3], argv[4], base_hash,
                                 write_source, &result, error, sizeof(error));
    if (renamed != SE_SAVE_OK) {
        fprintf(stderr, "synapse-editor: %s\n",
                error[0] ? error : "cannot rename note");
        se_rename_result_free(&result);
        return renamed == SE_SAVE_CONFLICT ? 3 : 1;
    }
    if (format == OUTPUT_JSON) {
        size_t size = 0;
        char *json = se_rename_json(&result, &size);
        if (!json) {
            se_rename_result_free(&result);
            return 1;
        }
        write_json(json, size);
    } else {
        printf("Editor rename: %s -> %s, %zu bytes, renamed %s\n",
               result.source_note_id, result.destination_note_id,
               result.source_bytes, result.renamed ? "yes" : "no");
    }
    se_rename_result_free(&result);
    return 0;
}

static int command_rewrite_backlinks(int argc, char **argv) {
    if (argc < 5) return 2;
    output_format format = OUTPUT_TEXT;
    const char *plan_path = NULL;
    int write_source = 0;
    int format_seen = 0;
    for (int i = 3; i < argc; i++) {
        if (strcmp(argv[i], "--plan") == 0 && i + 1 < argc && !plan_path)
            plan_path = argv[++i];
        else if (strcmp(argv[i], "--write") == 0 && !write_source)
            write_source = 1;
        else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc
                 && !format_seen) {
            if (parse_format(argv[++i], &format) != 0) return 2;
            format_seen = 1;
        } else return 2;
    }
    if (!plan_path) return 2;
    char error[512] = {0};
    se_backlink_plan plan;
    se_backlink_plan_init(&plan);
    int loaded = se_backlink_plan_load(plan_path, &plan,
                                       error, sizeof(error));
    if (loaded != SE_SAVE_OK) {
        fprintf(stderr, "synapse-editor: %s\n",
                error[0] ? error : "cannot load backlink rewrite plan");
        se_backlink_plan_free(&plan);
        return loaded == SE_SAVE_CONFLICT ? 3 : 1;
    }
    int rewritten = se_backlink_rewrite(argv[2], &plan, write_source,
                                        error, sizeof(error));
    if (rewritten != SE_SAVE_OK) {
        fprintf(stderr, "synapse-editor: %s\n",
                error[0] ? error : "cannot rewrite backlinks transactionally");
        se_backlink_plan_free(&plan);
        return rewritten == SE_SAVE_CONFLICT ? 3 : 1;
    }
    if (format == OUTPUT_JSON) {
        size_t size = 0;
        char *json = se_backlink_json(&plan, &size);
        if (!json) {
            se_backlink_plan_free(&plan);
            return 1;
        }
        write_json(json, size);
    } else {
        printf("Editor backlink rewrite: %zu files, %zu replacements, wrote %s\n",
               plan.file_count, plan.replacement_count,
               plan.wrote ? "yes" : "no");
    }
    se_backlink_plan_free(&plan);
    return 0;
}

static int command_import_attachment(int argc, char **argv) {
    if (argc < 8) return 2;
    output_format format = OUTPUT_TEXT;
    const char *source_path = NULL;
    const char *source_hash = NULL;
    int collision = -1;
    int write_source = 0;
    int format_seen = 0;
    for (int i = 4; i < argc; i++) {
        if (strcmp(argv[i], "--source-file") == 0 && i + 1 < argc
            && !source_path) {
            source_path = argv[++i];
        } else if (strcmp(argv[i], "--source-sha256") == 0 && i + 1 < argc
                   && !source_hash) {
            source_hash = argv[++i];
        } else if (strcmp(argv[i], "--collision") == 0 && i + 1 < argc
                   && collision < 0) {
            const char *value = argv[++i];
            if (strcmp(value, "fail") == 0)
                collision = SE_ATTACHMENT_COLLISION_FAIL;
            else if (strcmp(value, "deduplicate") == 0)
                collision = SE_ATTACHMENT_COLLISION_DEDUPLICATE;
            else return 2;
        } else if (strcmp(argv[i], "--write") == 0 && !write_source) {
            write_source = 1;
        } else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc
                   && !format_seen) {
            if (parse_format(argv[++i], &format) != 0) return 2;
            format_seen = 1;
        } else return 2;
    }
    if (!source_path || collision < 0
        || (source_hash && !valid_sha256(source_hash))
        || (write_source && !source_hash)) return 2;

    char error[512] = {0};
    unsigned char *content = NULL;
    size_t content_size = 0;
    if (se_read_regular_path(source_path, SE_ATTACHMENT_LIMIT,
                             &content, &content_size,
                             error, sizeof(error)) != 0) {
        fprintf(stderr, "synapse-editor: %s\n",
                error[0] ? error : "cannot read local attachment source");
        free(content);
        return 1;
    }
    se_attachment_result result;
    int imported = se_attachment_import(argv[2], argv[3], content, content_size,
                                        source_hash, collision, write_source,
                                        &result, error, sizeof(error));
    free(content);
    if (imported != SE_SAVE_OK) {
        fprintf(stderr, "synapse-editor: %s\n",
                error[0] ? error : "cannot import attachment");
        se_attachment_result_free(&result);
        return imported == SE_SAVE_CONFLICT ? 3 : 1;
    }
    if (format == OUTPUT_JSON) {
        size_t size = 0;
        char *json = se_attachment_json(&result, &size);
        if (!json) {
            se_attachment_result_free(&result);
            return 1;
        }
        write_json(json, size);
    } else {
        printf("Editor attachment import: %s, %zu bytes, imported %s, "
               "deduplicated %s, mode %04o\n",
               result.attachment_id, result.source_bytes,
               result.imported ? "yes" : "no",
               result.deduplicated ? "yes" : "no", (unsigned)result.mode);
    }
    se_attachment_result_free(&result);
    return 0;
}

static int command_apply(int argc, char **argv) {
    if (argc < 5) return 2;
    output_format format = OUTPUT_TEXT;
    const char *plan = NULL;
    int write_source = 0;
    for (int i = 3; i < argc; i++) {
        if (strcmp(argv[i], "--plan") == 0 && i + 1 < argc && !plan)
            plan = argv[++i];
        else if (strcmp(argv[i], "--write") == 0 && !write_source)
            write_source = 1;
        else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) {
            if (parse_format(argv[++i], &format) != 0) return 2;
        } else return 2;
    }
    if (!plan) return 2;
    char error[512] = {0};
    se_document document; se_document_init(&document);
    if (se_document_open(&document, argv[2], error, sizeof(error)) != 0) {
        fprintf(stderr, "synapse-editor: %s\n",
                error[0] ? error : "cannot open source document");
        se_document_free(&document);
        return 1;
    }
    se_plan_stats stats;
    int applied = se_apply_plan_file(&document, plan, &stats,
                                     error, sizeof(error));
    if (applied != SE_SAVE_OK) {
        fprintf(stderr, "synapse-editor: %s\n",
                error[0] ? error : "cannot apply editor plan");
        se_document_free(&document);
        return applied == SE_SAVE_CONFLICT ? 3 : 1;
    }
    int wrote = 0;
    if (write_source) {
        int saved = se_document_save(&document, &wrote, error, sizeof(error));
        if (saved != SE_SAVE_OK) {
            fprintf(stderr, "synapse-editor: %s\n",
                    error[0] ? error : "cannot save source document");
            se_document_free(&document);
            return saved == SE_SAVE_CONFLICT ? 3 : 1;
        }
    }
    if (format == OUTPUT_JSON) {
        size_t size = 0;
        char *json = se_result_json(&document, &stats, wrote, &size);
        if (!json) { se_document_free(&document); return 1; }
        write_json(json, size);
    } else {
        char result_hash[SE_HASH_HEX_SIZE];
        if (se_document_sha256(&document, result_hash) != 0) {
            se_document_free(&document);
            return 1;
        }
        int changed = document.size != stats.base_bytes
                      || strcmp(result_hash, stats.base_sha256) != 0;
        printf("Editor result: %zu bytes, changed %s, wrote %s, undo %zu, redo %zu\n",
               document.size, changed ? "yes" : "no", wrote ? "yes" : "no",
               document.undo_count, document.redo_count);
    }
    se_document_free(&document);
    return 0;
}

static int command_watch(int argc, char **argv) {
    if (argc < 5) return 2;
    output_format format = OUTPUT_TEXT;
    const char *base_hash = NULL;
    int timeout_ms = 1000;
    int timeout_seen = 0;
    for (int i = 3; i < argc; i++) {
        if (strcmp(argv[i], "--base-sha256") == 0 && i + 1 < argc && !base_hash)
            base_hash = argv[++i];
        else if (strcmp(argv[i], "--timeout-ms") == 0 && i + 1 < argc
                 && !timeout_seen) {
            char *end = NULL;
            long value = strtol(argv[++i], &end, 10);
            if (!end || *end || value < 0 || value > SE_WATCH_TIMEOUT_MAX_MS)
                return 2;
            timeout_ms = (int)value;
            timeout_seen = 1;
        } else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) {
            if (parse_format(argv[++i], &format) != 0) return 2;
        } else return 2;
    }
    if (!base_hash || !valid_sha256(base_hash)) return 2;
    char error[512] = {0};
    se_document document; se_document_init(&document);
    if (se_document_open(&document, argv[2], error, sizeof(error)) != 0) {
        fprintf(stderr, "synapse-editor: %s\n",
                error[0] ? error : "cannot open watched source");
        se_document_free(&document);
        return 1;
    }
    int changed = strcmp(base_hash, document.base_sha256) != 0;
    if (!changed && se_document_watch(&document, timeout_ms, &changed,
                                      error, sizeof(error)) != 0) {
        fprintf(stderr, "synapse-editor: %s\n",
                error[0] ? error : "cannot watch source document");
        se_document_free(&document);
        return 1;
    }
    if (format == OUTPUT_JSON) {
        size_t size = 0;
        char *json = se_watch_json(base_hash, timeout_ms, changed, &size);
        if (!json) { se_document_free(&document); return 1; }
        write_json(json, size);
    } else {
        printf("Editor watch: changed %s, timeout %d ms\n",
               changed ? "yes" : "no", timeout_ms);
    }
    se_document_free(&document);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        puts("synapse-editor " SE_VERSION);
        return 0;
    }
    if (argc == 2 && (strcmp(argv[1], "--help") == 0
                      || strcmp(argv[1], "-h") == 0)) {
        usage(stdout);
        return 0;
    }
    int result = 2;
    if (argc >= 2 && strcmp(argv[1], "inspect") == 0)
        result = command_inspect(argc, argv);
    else if (argc >= 2 && strcmp(argv[1], "apply") == 0)
        result = command_apply(argc, argv);
    else if (argc >= 2 && strcmp(argv[1], "create") == 0)
        result = command_create(argc, argv);
    else if (argc >= 2 && strcmp(argv[1], "rename") == 0)
        result = command_rename(argc, argv);
    else if (argc >= 2 && strcmp(argv[1], "rewrite-backlinks") == 0)
        result = command_rewrite_backlinks(argc, argv);
    else if (argc >= 2 && strcmp(argv[1], "import-attachment") == 0)
        result = command_import_attachment(argc, argv);
    else if (argc >= 2 && strcmp(argv[1], "watch") == 0)
        result = command_watch(argc, argv);
    if (result == 2) usage(stderr);
    return result;
}
