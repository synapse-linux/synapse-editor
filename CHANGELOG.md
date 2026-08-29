# Changelog

## Unreleased — 0.1.0-alpha.2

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
