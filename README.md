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
synapse-editor rename /path/to/vault 'Old note.md' 'folder/New note.md' --base-sha256 HASH --format json
synapse-editor rename /path/to/vault 'Old note.md' 'folder/New note.md' --base-sha256 HASH --write --format json
synapse-editor rewrite-backlinks /path/to/vault --plan backlink-transaction.json --format json
synapse-editor rewrite-backlinks /path/to/vault --plan backlink-transaction.json --write --format json
synapse-editor import-attachment /path/to/vault 'assets/diagram.png' --source-file diagram.png --collision fail --format json
synapse-editor import-attachment /path/to/vault 'assets/diagram.png' --source-file diagram.png --source-sha256 HASH --collision fail --write --format json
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

`rename` validates a source note against a required base SHA-256 and previews by
default. Explicit `--write` moves the same verified inode to a distinct safe
vault-relative `.md` identity with `RENAME_NOREPLACE`. The destination parent
must already exist. The command never rewrites backlinks or any other note.

`rewrite-backlinks` previews or publishes one CAS-bound transaction spanning up
to 1,024 Markdown files, 4,096 replacements and 64 MiB of aggregate source and
result bytes. Each operation carries an exact source range and preimage produced
by Synapse Doc. Every file is loaded and staged before publication. A
non-blocking exclusive vault lock serializes competing backlink transactions;
other writers remain subject to the per-file CAS checks. Explicit `--write`
retains every original as a private same-directory preimage while
exchanging the new files; a handled conflict or publication failure rolls all
exchanged files back in reverse order. The command never parses Markdown or
renames the note namespace.

`import-attachment` copies at most 64 MiB of arbitrary local binary bytes to a
safe non-Markdown vault-relative identity. Preview may calculate the digest;
`--write` requires that digest as `--source-sha256`. The required collision
policy is either `fail` or `deduplicate`. Neither policy overwrites: deduplication
succeeds only when an existing private one-link regular file has exactly the
requested bytes. The parent must already exist. Import never downloads remote
content and never inserts a Markdown reference.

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

Existing note rename verifies source device, inode, link count, exact content and
base SHA-256 before moving the name. Source and destination parents are rebound
to the configured vault path before and after publication. The destination
cannot exist. Failed post-publication verification attempts a no-replace rollback
and never reports success for an ambiguous state.

Backlink rewrite opens every plan file descriptor-relative beneath the same
vault, validates its source hash, byte count, UTF-8 boundaries and exact
preimages, and builds all lossless result buffers before creating temporaries.
It then revalidates all CAS bases, exchanges each staged result while retaining
the original inode, verifies every visible result and syncs every parent. A
handled failure rolls back all exchanges before removing staged bytes. No
success receipt is emitted after an uncertain post-publication state, and the
caller must reconcile rather than retry.

Attachment import reads a separately verified current-user-owned one-link source
into a bounded buffer, binds the request to its SHA-256, and writes a mode-`0600`
private same-parent temporary. File sync, parent rebinding,
`RENAME_NOREPLACE`, destination hash verification and directory sync precede an
`imported=true` receipt. A failed post-publication check removes only the proven
created inode. A concurrent identical importer can return `deduplicated=true`;
a different or unsafe existing entry remains a typed conflict.

## Safe profile

- Source document or initial create content: at most 16 MiB of valid non-NUL UTF-8.
- Local attachment source: at most 64 MiB of arbitrary binary bytes.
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
- Rename preserves the source inode, mode, bytes and extended attributes; source
  and destination IDs must be distinct safe relative `.md` paths.
- Rename never edits backlinks, frontmatter, aliases or any other Markdown file.
- Attachment IDs have at most 64 non-hidden components and may not end in `.md`;
  imported files are mode `0600` and never replace any entry.
- Attachment import performs no network request and no implicit Markdown edit.
- Backlink transactions contain 1–1,024 unique canonical note IDs, at most 4,096
  non-overlapping exact-preimage replacements and at most 64 MiB each of
  aggregate base/result bytes.
- Backlink rewrite is dry-run by default; a successful write is all-or-nothing
  for handled conflicts and I/O failures with a successful rollback.
- Human output is deterministic `en_US`; JSON is locale-neutral.

## Boundary

This alpha proves versioned direct-argv JSON behavior. It intentionally publishes
no shared-library ABI yet. Markdown semantics and source-range discovery belong
to Synapse Doc; this component owns only the raw lossless buffer, history,
conflict detection, watching and atomic publication.

Only synthetic copies were written during qualification. Long-lived collaborative sessions, formatting commands, crash-journal recovery,
remote attachment acquisition and Synapse OS composition remain later gates.
