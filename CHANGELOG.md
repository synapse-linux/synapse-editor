# Changelog

## Unreleased — 0.1.0-alpha.5

- Add dry-run-by-default `synapse.editor.backlink-rewrite-plan/v1` and
  `synapse.editor.backlink-rewrite/v1` multi-file CAS contracts.
- Validate up to 1,024 unique Markdown files, 4,096 exact source preimages and
  bounded aggregate source/result bytes before staging any publication.
- Retain every original inode during atomic exchanges and roll all visible
  changes back in reverse order on handled conflicts and injected publication
  failures.
- Keep namespace rename, Markdown parsing and target resolution outside the
  transaction; ambiguous post-write outcomes are never retried.

## 0.1.0-alpha.4

- Re-license the first-party lossless mutation provider under the MIT License.
- Add dry-run-by-default `synapse.editor.attachment-import/v1` for bounded local
  binary sources and non-Markdown vault-relative destinations.
- Require explicit `fail` or exact-byte `deduplicate` collision policy and a
  source SHA-256 for every write.
- Publish private mode-`0600` attachments through same-parent temporaries,
  `RENAME_NOREPLACE`, parent rebinding, content verification and directory sync.
- Keep remote acquisition and Markdown reference insertion outside attachment
  import authority.

## 0.1.0-alpha.3

- Add dry-run-by-default `synapse.editor.rename/v1` with a required source
  SHA-256 compare-and-swap precondition.
- Move only the verified source inode through `renameat2(RENAME_NOREPLACE)`,
  preserving bytes, mode and extended attributes without replacing any entry.
- Rebind and sync source/destination parents, verify post-move identity and
  attempt a no-overwrite rollback for failed postconditions.
- Keep backlink, alias, frontmatter and multi-file rewriting outside this atomic
  namespace-only gate.

## 0.1.0-alpha.2

- Add dry-run-by-default `synapse.editor.create/v1` for safe vault-relative note
  creation from separately verified initial UTF-8 content.
- Publish new mode-`0600` notes through private same-parent temporaries and
  `renameat2(RENAME_NOREPLACE)` without overwriting existing entries.
- Verify parent path binding, created inode, size, content hash and directory
  durability before a successful receipt; return typed conflicts to concurrent
  creators or moved-parent races.
- Reject absolute, traversing or hidden IDs, missing or symlinked parents, unsafe
  directory permissions, invalid content and existing regular/symlink/hardlink
  targets.

## 0.1.0-alpha.1

- Add bounded lossless UTF-8 document loading and exact source receipts.
- Add exact-major replace/undo/redo plans with half-open byte ranges.
- Add dry-run-by-default result contracts and explicit conflict-safe writes.
- Add device/inode/SHA-256 conflict detection before publication.
- Add same-directory `RENAME_EXCHANGE` publication with rollback verification,
  POSIX mode preservation, bounded xattr copying and file/directory sync.
- Add bounded inotify watching verified by source identity and hash.
- Reject symlinks, hardlinks, unsafe parents, foreign ownership, invalid UTF-8,
  embedded NUL, split code points and inputs beyond declared limits.
