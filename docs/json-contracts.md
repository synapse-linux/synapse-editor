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

## `synapse.editor.watch/v1`

Successful bounded watcher result containing exactly:

- `schema`: exact value `synapse.editor.watch/v1`;
- `baseSha256`: caller-provided lowercase base digest;
- `timeoutMs`: requested 0–30,000 ms interval;
- `changed`: whether source identity/content differs from the base.

A digest already stale when the command starts returns `changed=true`
immediately. In-window inotify events are followed by identity/hash verification;
unrelated events do not set `changed`.
