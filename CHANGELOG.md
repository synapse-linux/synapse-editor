# Changelog

## Unreleased — 0.1.0-alpha.1

- Add bounded lossless UTF-8 document loading and exact source receipts.
- Add exact-major replace/undo/redo plans with half-open byte ranges.
- Add dry-run-by-default result contracts and explicit conflict-safe writes.
- Add device/inode/SHA-256 conflict detection before publication.
- Add same-directory `RENAME_EXCHANGE` publication with rollback verification,
  POSIX mode preservation, bounded xattr copying and file/directory sync.
- Add bounded inotify watching verified by source identity and hash.
- Reject symlinks, hardlinks, unsafe parents, foreign ownership, invalid UTF-8,
  embedded NUL, split code points and inputs beyond declared limits.
