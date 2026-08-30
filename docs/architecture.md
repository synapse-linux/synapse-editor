# Architecture

```text
owned regular UTF-8 file
        │ descriptor-relative open, no symlinks/hardlinks
        ▼
lossless source buffer + base SHA-256/device/inode
        │
        ├── exact synapse.editor.plan/v1
        │       ├── replace [startByte,endByte)
        │       ├── undo
        │       └── redo
        ▼
bounded current buffer + inverse history
        │
        ├── preview ─────────► synapse.editor.result/v1
        │
        ├── watch/inotify ───► synapse.editor.watch/v1
        │
        └── explicit --write
                │ verify base identity/hash
                │ private same-directory temporary
                │ preserve mode + bounded xattrs; fsync
                │ verify base identity/hash again
                │ renameat2(RENAME_EXCHANGE)
                │ verify exchanged original or roll back
                ▼
             new source

vault + relative .md ID + verified initial UTF-8 file
        │ preview: validate destination absence
        └── explicit --write
                │ private same-parent mode-0600 temporary
                │ file sync + RENAME_NOREPLACE + identity/hash verification
                │ directory sync
                ▼
        synapse.editor.create/v1

vault + source ID + destination ID + required base SHA-256
        │ preview: verify source CAS and destination absence
        └── explicit --write
                │ rebind both existing parents beneath vault
                │ RENAME_NOREPLACE across parent descriptors
                │ verify same inode/mode/bytes/hash at destination
                │ sync destination and source parents
                │ rollback without overwrite on failed postcondition
                ▼
        synapse.editor.rename/v1

Doc-authorized source ranges + exact per-note CAS bases
        │ preview: load every note and validate every preimage
        └── explicit --write
                │ stage all result buffers in private same-parent files
                │ verify every base and parent again
                │ exchange each result while retaining every original inode
                │ verify and sync complete visible set
                │ rollback every exchange in reverse on handled failure
                ▼
        synapse.editor.backlink-rewrite/v1

local binary source + attachment ID + required collision policy
        │ preview: hash source and validate destination
        └── explicit --write + required source SHA-256
                │ private same-parent mode-0600 temporary + file sync
                │ rebind existing parent beneath vault
                │ RENAME_NOREPLACE + destination byte/hash verification
                │ directory sync; optional exact-byte deduplication
                ▼
        synapse.editor.attachment-import/v1
```

## Lossless editing boundary

The buffer contains the exact bytes loaded from the source. The editor accepts
only valid non-NUL UTF-8, but assigns no meaning to Markdown constructs. A
replacement changes exactly one half-open byte range. Prefix, suffix, line
endings, frontmatter ordering, whitespace and unknown extensions remain
byte-identical unless the plan explicitly selects them.

Every replacement stores both removed and inserted bytes. Undo applies the
inverse without creating a new history entry; redo reapplies the original.
Applying a new edit after undo clears the redo branch. Source/result size,
operation count and combined history payload have independent bounds. Ranges
that split a UTF-8 code point fail before mutation.

Synapse Doc remains the parser and source-range authority. A future Knowledge
client can combine `synapse.doc.links/v1` ranges with this editor contract without
copying either implementation.

## File-system boundary

Paths are walked one component at a time with directory descriptors and
`O_NOFOLLOW`; parent traversal components are rejected. The source and plan must
be current-user-owned regular files with exactly one hard link. The final parent
directory must be owned by the current user and not group/world writable. No
absolute path is emitted in contracts.

Opening captures SHA-256, byte count, device and inode. `baseSha256` in the plan
must match before operations run. Saving verifies the original identity and hash
before and after preparing the replacement.

Publication uses a private same-directory file with a random name. The editor
copies mode and bounded extended attributes, syncs the file, and exchanges it
atomically with the source. The old source remains at the temporary name until
its device, inode and SHA-256 are verified. A race discovered after exchange is
exchanged back; only a verified publication removes the old source and syncs the
directory. There is deliberately no weaker rename fallback when atomic exchange
is unavailable.

Exclusive creation starts from a separately verified initial-content file and a
safe descriptor-relative `.md` ID. Hidden path components are rejected so create
cannot publish into ignored metadata such as `.obsidian`. Its existing parent is
opened beneath the owned vault without following symlinks. Preview proves only the current bounded
preconditions. Explicit publication uses a private mode-`0600` temporary and
`RENAME_NOREPLACE`; it cannot overwrite a regular file, symlink or any other
entry. The parent descriptor is rebound to the configured vault-relative path
before publication and again before success, so a moved parent causes rollback
rather than publication under a stale location. The published inode, content
size and hash are checked before syncing the parent and emitting `created=true`.

Existing-note rename uses the same safe vault-relative ID and parent-opening
rules for both names. The source is opened and read as a one-link regular file;
its device, inode, mode, exact bytes and caller-supplied base SHA-256 form the
compare-and-swap precondition. After a second source verification,
`RENAME_NOREPLACE` atomically changes only the namespace entry. The destination
is then reopened and proven to be the same inode with unchanged content and mode.
Both directory descriptors are synced, with a single sync when they identify the
same directory.

A parent move, source race or failed postcondition triggers a reverse
`RENAME_NOREPLACE` only when the destination still names the verified source and
the original source name is absent. Failure to prove or complete that rollback
is reported as uncertain and never as success. No other Markdown file is opened,
so backlink rewrite is explicitly outside this single-file namespace operation.

Multi-file backlink rewrite consumes only raw byte ranges and preimages that a
Doc-authorized client placed in the exact plan. Every note is independently
opened through the vault descriptor, content-hash checked and transformed in
memory before any temporary is created. Operations address the original source,
are non-overlapping and preserve every byte outside their explicit ranges.

Publication holds a non-blocking exclusive lock on the opened vault directory,
prepares all files first, then rechecks every base and parent. Competing
backlink transactions therefore cannot interleave. Each `RENAME_EXCHANGE` leaves the original inode at its private temporary name until
the complete visible result set is verified and directory-synced. A handled
conflict, injected exchange failure or failed postcondition exchanges prior
files back in reverse order and removes staged results. An uncertain rollback or
post-commit cleanup returns no success receipt; callers reconcile in read-only
mode and never retry the write. The note namespace rename is not part of this
transaction.

Attachment import accepts arbitrary bytes but keeps source and destination
bounded independently from Markdown documents. The local source is read through
the same owned, one-link, regular-file path discipline, with no UTF-8 requirement.
A write requires the digest of the exact buffered source. Attachment identities
reuse the non-hidden descriptor-relative path rules but reject `.md` suffixes so
note creation cannot be bypassed.

The destination parent must already exist and remain rebound to the configured
vault. A private mode-`0600` temporary is synced and published with
`RENAME_NOREPLACE`; the created inode, size and SHA-256 are verified before and
after directory sync. Rollback removes a destination only while it still names
the proven created inode. The `deduplicate` collision policy never replaces an
entry: it succeeds only for an owned private one-link regular file with identical
size and SHA-256. Editor performs no network access and does not modify a note to
insert an attachment reference.

## Watch boundary

The watcher attaches inotify to the already-open parent descriptor through
`/proc/self/fd`. It never trusts an event as proof of a content change. After
installation and after every bounded event batch it performs the same device,
inode and SHA-256 verification. Events for other files therefore remain inert;
queue overflow fails conservatively as changed. The wait is monotonic-clock
bounded to 30 seconds.

## Integration boundary

This repository exposes exact-major process contracts and an internal C core.
No installed header or shared-library ABI exists in Alpha 1. This keeps future
ABI design subordinate to proven Knowledge/Doc/Files usage rather than freezing
premature structures. The CLI itself is useful over SSH and without Wayland.
