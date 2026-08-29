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

## `synapse.editor.watch/v1`

Successful bounded watcher result containing exactly:

- `schema`: exact value `synapse.editor.watch/v1`;
- `baseSha256`: caller-provided lowercase base digest;
- `timeoutMs`: requested 0–30,000 ms interval;
- `changed`: whether source identity/content differs from the base.

A digest already stale when the command starts returns `changed=true`
immediately. In-window inotify events are followed by identity/hash verification;
unrelated events do not set `changed`.
