<!-- SPDX-License-Identifier: MIT -->
# ADR 0002: Direct-Argv Exact-Major JSON CLI Authority Without a Public C ABI in Alpha

- **Status:** Accepted
- **Date:** 2026-08-29 (updated through `0.1.0-alpha.5`)
- **Context:** Early integration across Synapse Doc, Knowledge, and Files needs deterministic, inspectable mutation semantics before data structures and client workflows stabilize. Publishing an installed C header and shared-library ABI prematurely would freeze internal structs (`se_document`, `se_backlink_plan`) and couple future graphical hosts to evolving alpha internals.
- **Decision:** Expose Synapse Editor during Alpha solely as a hardened C17 CLI executable (`synapse-editor`) invoked via direct `argv` with exact-major, exact-field-count, path-free JSON contracts (`synapse.editor.*/v1`, output bounded to `<= 64 MiB`, parser nesting depth `64`), deterministic `en_US` human text output, and typed exit codes (`0` success, `1` error/uncertain, `2` usage, `3` typed conflict). Do not install public headers or a shared-library ABI in `0.1.0-alpha.*`.
- **Consequences:**
  - All seven subcommands (`inspect`, `apply`, `create`, `rename`, `rewrite-backlinks`, `import-attachment`, `watch`) are directly testable over CLI/SSH without Wayland, a daemon, or a graphical shell.
  - Unknown fields, trailing JSON garbage, unsupported schema majors, and duplicate mutation flags fail closed.
  - Local filesystem paths never leak into JSON receipts, preventing accidental host-path disclosure in downstream logs or UIs.
  - High-frequency callers incur process-spawn overhead until real Knowledge/Doc/Files usage justifies specifying a versioned shared-library ABI in a later gate.
