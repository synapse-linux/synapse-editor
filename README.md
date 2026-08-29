# Synapse Editor

Bounded, lossless UTF-8 source-editing authority for future Synapse Knowledge,
Doc and Files clients. It edits half-open byte ranges without parsing or
normalizing Markdown, so unknown syntax remains byte-identical outside the
explicit replacement ranges.

```bash
synapse-editor inspect Note.md --format json
synapse-editor apply Note.md --plan edit.json --format json
synapse-editor apply Note.md --plan edit.json --write --format json
synapse-editor create /path/to/vault 'New note.md' --content-file initial.md --format json
synapse-editor create /path/to/vault 'New note.md' --content-file initial.md --write --format json
synapse-editor watch Note.md --base-sha256 HASH --timeout-ms 1000 --format json
```

`apply` is a preview unless `--write` is present. Every plan carries the source
SHA-256 it was authored against. A stale plan exits as a conflict before any
mutation. Undo and redo are real bounded history operations in the same session,
not reconstructed Markdown transformations.

`create` is also a preview unless `--write` is present. It accepts a safe
vault-relative `.md` identity whose parent already exists, reads the initial
bytes from a separately verified owned regular file, and publishes with
`renameat2(RENAME_NOREPLACE)`. It never replaces an existing path.

## Plan example

```json
{
  "schema": "synapse.editor.plan/v1",
  "baseSha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
  "operations": [
    {
      "op": "replace",
      "startByte": 10,
      "endByte": 15,
      "text": "Knowledge"
    },
    { "op": "undo" },
    { "op": "redo" }
  ]
}
```

Ranges address the current buffer after all preceding operations. They must lie
on UTF-8 code-point boundaries. Insert is `startByte == endByte`; delete uses an
empty `text` value.

## Conflict-safe atomic writes

A document is opened through descriptor-relative, non-symlinked path traversal.
The editor records its SHA-256, device and inode. Before saving, it verifies the
same identity and content twice, writes and syncs a private same-directory file,
preserves POSIX permissions and bounded extended attributes, then publishes via
Linux `renameat2(RENAME_EXCHANGE)`. The exchanged original is verified before it
is removed. A concurrent identity/content change causes rollback rather than
silent overwrite.

Unchanged final content is verified but not rewritten, avoiding inode churn.
The `watch` command uses bounded inotify waits plus the same identity/hash check;
unrelated directory events do not become false document conflicts.

New notes use a private same-parent temporary, mode `0600`, file and directory
sync, and an exclusive atomic rename. A concurrent creator has exactly one
winner; every loser receives a typed conflict. The target identity, exact bytes
and SHA-256 are verified before a success receipt is emitted.

## Safe profile

- Source document or initial create content: at most 16 MiB of valid non-NUL UTF-8.
- Plan: at most 8 MiB and 4,096 exact operations.
- Combined undo/redo payload: at most 64 MiB.
- JSON output: at most 64 MiB.
- Watch timeout: 0–30,000 ms.
- Extended-attribute names: 64 KiB; values: 1 MiB aggregate.
- Maximum path depth: 64; path length: 4,096 bytes.
- Source and plan must be current-user-owned regular files with one hard link.
- The immediate parent must be current-user-owned and not group/world writable.
- Source, plan and create-content files and parent path components may not be symlinks.
- Create IDs are relative `.md` paths with at most 64 non-hidden components; the parent must exist.
- New notes are private mode `0600` and never replace any existing directory entry.
- Human output is deterministic `en_US`; JSON is locale-neutral.

## Boundary

This alpha proves versioned direct-argv JSON behavior. It intentionally publishes
no shared-library ABI yet. Markdown semantics and source-range discovery belong
to Synapse Doc; this component owns only the raw lossless buffer, history,
conflict detection, watching and atomic publication.

Only synthetic copies were written during qualification. GUI integration,
long-lived multi-document sessions, formatting commands, collaborative merging,
rename, attachment import, packaging and Synapse OS composition remain later gates.
