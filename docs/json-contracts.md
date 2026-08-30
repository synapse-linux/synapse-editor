# JSON contracts

All schema majors and object fields are exact. Paths never appear in output.
Text values are valid non-NUL UTF-8; offsets are bytes.

## `synapse.editor.document/v1`

`inspect` output:

- `schema`: exact value `synapse.editor.document/v1`;
- `sourceSha256`: lowercase SHA-256 of the exact source bytes;
- `sourceBytes`: source byte count;
- `text`: exact source content.

## `synapse.editor.plan/v1`

Input object with exactly:

- `schema`: exact value `synapse.editor.plan/v1`;
- `baseSha256`: lowercase SHA-256 required to match the opened source;
- `operations`: ordered array with at most 4,096 entries.

A replace operation contains exactly `op`, `startByte`, `endByte` and `text`.
`op` is `replace`; the half-open range addresses the current buffer and must not
split UTF-8. Undo and redo objects contain only `op`, with value `undo` or
`redo`. Empty history is an error. A new replacement clears the redo branch.

## `synapse.editor.result/v1`

Successful preview or write result containing exactly:

- `schema`, `baseSha256`, `resultSha256`;
- `baseBytes`, `resultBytes`;
- `changed`, `wrote`;
- `summary`;
- exact resulting `text`.

`summary` contains `operations`, `replacements`, `undos`, `redos`, `undoDepth`
and `redoDepth`. `changed` compares the final bytes with the plan base. `wrote`
is true only after a verified atomic publication; a no-op `--write` remains
false.

A plan/base or save-time conflict exits with status 3 and does not emit a success
contract. Usage errors exit 2; other contract, bound and I/O failures exit 1.

## `synapse.editor.create/v1`

`create VAULT NOTE_ID --content-file FILE` validates a proposed exclusive note
creation without mutation. `--write` requests publication. The result contains
exactly:

- `schema`: exact value `synapse.editor.create/v1`;
- `noteId`: the exact validated vault-relative `.md` identity;
- `sourceSha256`: lowercase SHA-256 of the exact initial bytes;
- `sourceBytes`: initial byte count, at most 16 MiB;
- `mode`: integer `384` (`0600`);
- `created`: `false` for a successful preview and `true` only after verified
  exclusive publication and directory sync.

The note parent must already exist under the descriptor-opened vault. Every note
component is bounded non-control UTF-8, may not be empty, `.` or `..`, and may
not start with `.`. Absolute IDs and symlinked, foreign-owned or
group/world-writable parents are
rejected. The content file follows the same owned one-link regular-file rules as
other Editor inputs. Existing destinations, including symlinks and hardlinks,
exit with status 3 and remain untouched. Concurrent creators have exactly one
success through `renameat2(RENAME_NOREPLACE)`.

## `synapse.editor.rename/v1`

`rename VAULT SOURCE_ID DESTINATION_ID --base-sha256 HASH` validates an
exclusive note move without mutation. `--write` requests publication. The
result contains exactly:

- `schema`: exact value `synapse.editor.rename/v1`;
- `sourceNoteId`: validated source vault-relative `.md` identity;
- `destinationNoteId`: distinct validated destination identity;
- `sourceSha256`: lowercase SHA-256 of the exact moved bytes;
- `sourceBytes`: source byte count, at most 16 MiB;
- `renamed`: `false` for a successful preview and `true` only after the same
  source inode is verified at the destination and both directory updates sync.

Both IDs follow the non-hidden create-ID profile and both parents must already
exist beneath the descriptor-opened vault. The source must be an owned one-link
regular UTF-8 file and its content must match `--base-sha256`. The destination
must not exist as any entry type. Source/base changes and destination collisions
exit with status 3. Publication uses `renameat2(RENAME_NOREPLACE)`; post-move
identity, content, parent binding or durability failures are rolled back without
overwrite when possible and otherwise fail as uncertain I/O errors. No success
contract is emitted for an ambiguous state. Rename does not inspect or rewrite
backlinks, aliases, frontmatter or any other note.

## `synapse.editor.backlink-rewrite-plan/v1`

`rewrite-backlinks VAULT --plan PLAN` consumes an exact object containing
`schema`, `sourceNoteId`, `destinationNoteId` and `files`. The two IDs describe
the already separate namespace rename and must be distinct safe Markdown IDs.
`files` contains 1–1,024 unique entries ordered by UTF-8 note ID. Each entry
contains exactly `noteId`, `baseSha256`, `baseBytes` and `operations`.

There are at most 4,096 operations across the transaction. Each operation
contains exactly `startByte`, `endByte`, `before` and `text`. Ranges are ordered,
non-overlapping half-open offsets into the unchanged base source, must lie on
UTF-8 boundaries and must exactly match the `before` bytes. Synapse Doc owns
creation of these semantic target replacements; Editor treats them only as raw
lossless byte edits. Aggregate source and result bytes are independently bounded
to 64 MiB, while each note remains bounded to 16 MiB.

## `synapse.editor.backlink-rewrite/v1`

A successful preview or write contains exactly:

- `schema`, `sourceNoteId`, `destinationNoteId` and `planSha256`;
- transaction totals `files` and `replacements`;
- `wrote`, true only after every replacement is published, verified, synced and
  every private preimage is removed;
- `results`, ordered by UTF-8 note ID.

Each result contains exactly `noteId`, `baseSha256`, `resultSha256`, `baseBytes`,
`resultBytes` and `replacements`. Preview is the default and always returns
`wrote=false` without mutation. Explicit `--write` loads and validates every
base before staging, retains every original inode during sequential atomic
exchange, verifies the complete visible set and rolls back all exchanged files
in reverse order on a handled conflict or publication failure. A typed CAS
conflict exits 3. An uncertain post-publication or rollback state exits 1 without
a success receipt and must be reconciled rather than retried.

The transaction does not rename the note, resolve links or parse Markdown. The
namespace rename and multi-file backlink rewrite remain two explicit
transactions.

## `synapse.editor.attachment-import/v1`

`import-attachment VAULT ATTACHMENT_ID --source-file FILE --collision POLICY`
validates an import without mutation. `POLICY` is exactly `fail` or
`deduplicate`. Preview may omit `--source-sha256`; explicit `--write` requires a
lowercase digest matching the exact local source bytes. The result contains
exactly:

- `schema`: exact value `synapse.editor.attachment-import/v1`;
- `attachmentId`: validated non-hidden vault-relative non-Markdown identity;
- `sourceSha256`: lowercase SHA-256 of the exact source bytes;
- `sourceBytes`: byte count from zero through 64 MiB;
- `mode`: integer `384` (`0600`);
- `collision`: exact requested policy;
- `imported`: true only after exclusive publication, verification, parent
  rebinding and directory sync;
- `deduplicated`: true only when a pre-existing or concurrently published
  private one-link regular file has exactly the requested size and SHA-256.

`imported` and `deduplicated` cannot both be true. A normal preview of an absent
destination has both false. A `deduplicate` preview may return
`deduplicated=true` when the exact attachment is already present.

The attachment parent must already exist beneath the descriptor-opened vault.
IDs follow the create path profile but may not end in `.md` under any case. The
source is a current-user-owned one-link regular file in a safe non-symlink path;
binary bytes including NUL are valid. `fail` rejects every existing entry.
`deduplicate` rejects different bytes and every symlink, hardlink, special file,
unsafe mode or foreign entry. Neither policy overwrites. The command performs no
network access and no Markdown mutation. Usage errors exit 2, typed source or
collision conflicts exit 3, and I/O or ambiguous post-publication failures exit
1 without a success receipt.

## `synapse.editor.watch/v1`

Successful bounded watcher result containing exactly:

- `schema`: exact value `synapse.editor.watch/v1`;
- `baseSha256`: caller-provided lowercase base digest;
- `timeoutMs`: requested 0–30,000 ms interval;
- `changed`: whether source identity/content differs from the base.

A digest already stale when the command starts returns `changed=true`
immediately. In-window inotify events are followed by identity/hash verification;
unrelated events do not set `changed`.
