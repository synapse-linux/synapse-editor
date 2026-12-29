<!-- SPDX-License-Identifier: MIT -->
# Synapse Editor

[![License: MIT](https://img.shields.io/badge/license-MIT-blue)](LICENSE)
[![Version](https://img.shields.io/badge/version-0.1.0--alpha.5-informational)](CHANGELOG.md)
[![Language: C17](https://img.shields.io/badge/language-C17-00599C)](Makefile)

Bounded, lossless UTF-8 source-editing and vault-mutation CLI authority for
Synapse Knowledge, Doc, and Files clients. Written in C17 for Linux, it applies
half-open byte-range edits without parsing or normalizing Markdown and executes
all mutating commands as read-only previews unless `--write` is explicitly
supplied. Current maturity: `0.1.0-alpha.5` (direct-argv JSON CLI; no public
shared-library C ABI yet).

## Features

- **Lossless UTF-8 byte-range editing** — applies half-open `[startByte, endByte)`
  replacements on UTF-8 code-point boundaries with bounded in-session `undo` and
  `redo` history (`<= 64 MiB`, `<= 4,096` operations) while leaving unknown
  Markdown syntax, BOM, CRLF, and whitespace byte-identical.
- **Dry-run by default** — `apply`, `create`, `rename`, `rewrite-backlinks`, and
  `import-attachment` validate preconditions and emit exact preview receipts
  without touching disk until `--write` is passed.
- **Double CAS SHA-256 and `renameat2` atomic publication** — verifies device,
  inode, parent binding, and SHA-256 twice before publishing via Linux
  `renameat2(RENAME_EXCHANGE)` or `renameat2(RENAME_NOREPLACE)`, rolling back
  handled races rather than silently overwriting.
- **Multi-file transactional backlink rewrites** — executes CAS-bound plans across
  1–1,024 unique Markdown files, up to 4,096 exact-preimage replacements, and
  64 MiB aggregate bounds under a non-blocking exclusive vault `flock`, retaining
  original inodes during exchange and rolling back in reverse order on handled
  failure.
- **Safe note creation, rename, and attachment import** — creates mode-`0600`
  notes, moves verified inodes without touching other files, and imports up to
  64 MiB local binary attachments under explicit `fail` or exact-byte
  `deduplicate` collision policies.
- **Bounded `inotify` source watch** — monitors an already-open parent descriptor
  via `/proc/self/fd` for 0–30,000 ms and confirms changes by identity and
  SHA-256 so unrelated directory events never trigger false conflicts.
- **Hardened path discipline and exact JSON contracts** — descriptor-relative
  `O_NOFOLLOW` traversal, single-link ownership checks, deterministic `en_US`
  text output, path-free `synapse.editor.*/v1` JSON receipts, and typed exit
  codes (`0`, `1`, `2`, `3`).

## Quick Start

### Prerequisites

- Linux kernel with `renameat2`, `inotify`, `getrandom`, and `flock` on a
  filesystem supporting `RENAME_EXCHANGE` and `RENAME_NOREPLACE`
- C17 compiler (`cc`), `make`, `pkg-config`, `json-c`, and OpenSSL `libcrypto`
- Python 3 (for randomized property and concurrency test suites)

### Build and Test

```bash
make
make test
```

### Basic Usage

```bash
# Inspect a source document to capture its base SHA-256 and exact text
./build/synapse-editor inspect ./vault/Note.md --format json

# Preview a lossless byte-range edit plan (no disk mutation)
./build/synapse-editor apply ./vault/Note.md --plan ./edit-plan.json --format json

# Publish atomically after verifying base SHA-256 and file identity twice
./build/synapse-editor apply ./vault/Note.md --plan ./edit-plan.json --write --format json

# Watch for external modifications for up to 1,000 ms
./build/synapse-editor watch ./vault/Note.md --base-sha256 HASH --timeout-ms 1000 --format json
```

## Documentation

- **[User Manual](docs/usermanual/index.adoc)** — command workflows (`inspect`,
  `apply`, `create`, `rename`, `rewrite-backlinks`, `import-attachment`,
  `watch`), exit code handling, and conflict recovery.
- **[Architecture (arc42)](docs/arc42/arc42-template.adoc)** — C4 diagrams,
  ADRs, runtime flows, quality scenarios, risks, glossary, and appendices
  (including [JSON Contracts](docs/json-contracts.md),
  [Architecture Overview](docs/architecture.md), and [Changelog](CHANGELOG.md)).

## Contributing

Follow the repository engineering and safety rules in [AGENTS.md](AGENTS.md)
and standard Git Flow (`feature/*` branches from and into `develop`; keep
packaging exclusively in `synapse-pkgbuilds/synapse-editor`). Run `make test`
and all compiler/sanitizer gates before submitting changes.

## License

First-party Synapse Editor source and documentation are licensed under the
[MIT License](LICENSE). Third-party runtime dependencies (`json-c`, OpenSSL
`libcrypto`) retain their own licenses and notices.
