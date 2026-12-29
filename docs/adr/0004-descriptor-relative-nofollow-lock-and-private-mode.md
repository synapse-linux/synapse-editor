<!-- SPDX-License-Identifier: MIT -->
# ADR 0004: Descriptor-Relative `O_NOFOLLOW` Traversal, Exclusive Vault Lock, and Mode-`0600` Creation

- **Status:** Accepted
- **Date:** 2026-08-30 (`0.1.0-alpha.1` through `0.1.0-alpha.5`)
- **Context:** Path-based operations on user vaults are vulnerable to symlink races, directory swaps, hardlink aliasing, permission leaks, and interleaved multi-file updates. Furthermore, vault-relative note and attachment identities come from external callers and may contain hostile characters or hidden metadata paths.
- **Decision:**
  1. Traverse every path one component at a time using directory file descriptors and `openat(..., O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)` bounded to `<= 64` components and `<= 4,096` bytes; reject `..`, control bytes, symlinks, foreign-owned files/directories, group/world-writable parents (`(st_mode & 0022) != 0`), and multiply linked files (`st_nlink != 1`).
  2. Enforce strict non-hidden relative vault identities: Markdown note IDs must end in `.md` (case-insensitive); attachment IDs must not end in `.md` (case-insensitive); neither may start any component with `.`. Rebind parent descriptors to the configured vault path before and after publication.
  3. Create all staging temporaries (`.synapse-editor-<pid>-<24-hex>.tmp` using `getrandom()`) and newly created notes or attachments with private mode `0600` (`O_CREAT | O_EXCL | O_NOFOLLOW`), while preserving existing file mode and bounded extended attributes (`<= 64 KiB` names, `<= 1 MiB` values) on in-place rewrites.
  4. Serialize competing multi-file `rewrite-backlinks` transactions with a non-blocking exclusive `flock(vault, LOCK_EX | LOCK_NB)` on the opened vault directory descriptor, returning conflict status `3` immediately on contention.
- **Consequences:**
  - Symlink escapes, hidden-directory writes, shell-metacharacter injection, and cross-user tampering fail closed without mutating target files.
  - Competing backlink transactions cannot interleave partial exchanges; non-backlink writers remain guarded by double per-file CAS checks.
  - Legitimate vaults using symlinks, hardlinks (`st_nlink > 1`), or shared-group writable directories are intentionally rejected by the Alpha safe profile.
