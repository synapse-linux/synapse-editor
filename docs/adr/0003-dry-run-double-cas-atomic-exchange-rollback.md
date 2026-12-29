<!-- SPDX-License-Identifier: MIT -->
# ADR 0003: Dry-Run-by-Default Mutations with Double CAS and `renameat2` Rollback

- **Status:** Accepted
- **Date:** 2026-08-30 (`0.1.0-alpha.1` through `0.1.0-alpha.5`)
- **Context:** Concurrent editors, sync tools, or stale client plans can race against note edits, note creation/rename, attachment import, and multi-file backlink rewrites. A standard POSIX `rename(2)` silently overwrites concurrent changes and destroys the competing inode, leaving no way to detect or undo a lost update.
- **Decision:**
  1. Make every mutating subcommand (`apply`, `create`, `rename`, `rewrite-backlinks`, `import-attachment`) a read-only preview by default; require explicit `--write` to modify disk.
  2. Require compare-and-swap (CAS) base verification (SHA-256 plus device, inode, size, `st_nlink == 1`, and parent-path rebinding) both before staging and immediately before publication.
  3. Publish in-place edits (`apply` and `rewrite-backlinks`) exclusively through Linux `renameat2(RENAME_EXCHANGE)`, retaining the original inode at the private temporary name until post-exchange verification and parent `fsync` complete. Roll back handled races or exchange failures in reverse order; never fall back to `rename(2)`.
  4. Publish exclusive creations, renames, and attachment imports exclusively through `renameat2(RENAME_NOREPLACE)`, never replacing an existing directory entry.
  5. Never emit a success receipt or automatically retry after an uncertain post-publication or rollback failure; exit `1` and require caller reconciliation.
- **Consequences:**
  - Competing writers, creators, renamers, or backlink transactions have at most one winner; losers exit cleanly with status `3` (`SE_SAVE_CONFLICT`) and zero silent overwrites.
  - Unchanged `apply --write` results skip publication (`wrote=false`), avoiding inode churn.
  - Filesystems or kernels lacking `renameat2` (`RENAME_EXCHANGE` / `RENAME_NOREPLACE`) fail safely without mutating the target.
  - Namespace `rename` and multi-file `rewrite-backlinks` remain two distinct explicit transactions without a crash-recovery journal in Alpha.
