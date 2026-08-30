# Synapse Editor agent contract

- The authority is a C17 lossless UTF-8 source buffer with half-open byte-range
  edits. Unknown Markdown syntax must survive byte-for-byte outside edited ranges.
- Prove behavior through versioned direct-argv JSON contracts before publishing
  a shared-library ABI or integrating a GUI.
- Opening, previewing, undo and redo never mutate source files. Writes require an
  explicit flag, the original SHA-256, stable file identity and atomic exchange.
- Reject symlinks, hard-linked files, special files, foreign-owned files, invalid
  UTF-8, embedded NUL, split-code-point ranges and inputs beyond declared bounds.
- Preserve POSIX permissions and bounded extended attributes. Never shell-evaluate
  paths, plan text, metadata or commands.
- Keep history, source, plan, JSON output, operation count and temporary files
  bounded. Clean failed/conflicting temporaries after successful rollback; if a
  rollback itself fails, preserve the only surviving original as a recovery file.
- Markdown parsing and semantic transformations belong to Synapse Doc. This
  component edits raw source ranges and must not normalize Markdown.
- Multi-file backlink plans require exact per-file SHA-256/byte counts, ordered
  non-overlapping source ranges and exact preimages. Stage every result before
  publication, retain every original during exchange, and roll back all handled
  failures without reporting partial success.
- Human CLI output is deterministic `en_US`; JSON identifiers are locale-neutral.
- Pass strict GCC/Clang, ASan/UBSan, analyzer, concurrency/conflict, hostile path,
  reproducibility, hardening and x86-64-baseline gates before packaging.
- Packaging belongs only in `synapse-pkgbuilds/synapse-editor`; do not add a
  PKGBUILD, install on a live system or compose into Synapse OS before acceptance.
