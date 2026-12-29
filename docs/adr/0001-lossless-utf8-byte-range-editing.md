<!-- SPDX-License-Identifier: MIT -->
# ADR 0001: Lossless Half-Open UTF-8 Byte-Range Editing Without Syntax Parsing

- **Status:** Accepted
- **Date:** 2026-08-29 (verified through `0.1.0-alpha.5`)
- **Context:** Notes authored across Synapse Knowledge, Doc, and Files may contain UTF-8 BOMs, CRLF line endings, custom frontmatter tags, fenced extensions, or future Markdown syntax. Re-serializing documents through a Markdown AST risks silently mutating whitespace, unknown extensions, or line endings outside the user's intended edit.
- **Decision:** Keep Synapse Editor strictly syntax-agnostic. Represent open documents in `src/editor.c` as exact, valid non-NUL UTF-8 byte buffers (`<= 16 MiB`) edited exclusively through half-open `[startByte, endByte)` byte ranges aligned on UTF-8 code-point boundaries. Record both removed and inserted slices per replacement so in-session `undo` and `redo` execute exact inverse byte operations within bounded history (`<= 64 MiB` aggregate payload, `<= 4,096` operations). Leave Markdown parsing, link resolution, and semantic range discovery exclusively to Synapse Doc.
- **Consequences:**
  - Bytes outside explicitly addressed replacement ranges remain byte-identical, preserving BOM, CRLF, whitespace, frontmatter ordering, and opaque syntax.
  - Ranges that split a multi-byte UTF-8 code point, introduce embedded NUL bytes, or exceed bounds fail closed before mutation.
  - Multi-file `rewrite-backlinks` plans require the caller (backed by Synapse Doc) to supply ordered, non-overlapping `[startByte, endByte)` ranges together with exact `before` preimages; Editor verifies exact preimage equality rather than parsing links.
  - Formatting, syntax-aware AST transforms, and live link discovery remain outside this component's authority.
