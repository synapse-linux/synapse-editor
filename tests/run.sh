#!/usr/bin/env bash
set -euo pipefail

binary=${1:?synapse-editor binary required}
root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT
chmod 0700 "$root"

[[ $($binary --version) == 'synapse-editor 0.1.0-alpha.4' ]]
$binary --help | grep -Fq 'Lossless bounded UTF-8 source editing'

source_file="$root/Knowledge Note.md"
cat >"$source_file" <<'EOF'
---
future: !unknown tagged-value
---
# Title

A café links to [[Target]].

```future-language
opaque::<syntax>
```
EOF
chmod 0640 "$source_file"
cp "$source_file" "$root/original.md"

$binary inspect "$source_file" --format json >"$root/inspect.json"
python - "$source_file" "$root/inspect.json" <<'PY'
import hashlib,json,os,sys
source,receipt=sys.argv[1:]
data=open(source,'rb').read(); value=json.load(open(receipt))
assert set(value)=={'schema','sourceSha256','sourceBytes','text'}
assert value['schema']=='synapse.editor.document/v1'
assert value['sourceSha256']==hashlib.sha256(data).hexdigest()
assert value['sourceBytes']==len(data)
assert value['text'].encode()==data
assert os.path.realpath(source) not in open(receipt).read()
PY

# BOM, CRLF, whitespace and unknown syntax survive a complete inspect/plan cycle.
python - "$root/crlf.md" "$root/crlf-plan.json" <<'PY'
import hashlib,json,sys
source,plan=sys.argv[1:]
data=b'\xef\xbb\xbf---\r\nfuture: !tag value  \r\n---\r\n# Heading\r\n'
open(source,'wb').write(data)
json.dump({'schema':'synapse.editor.plan/v1','baseSha256':hashlib.sha256(data).hexdigest(),
 'operations':[{'op':'replace','startByte':len(data),'endByte':len(data),'text':'x'},
               {'op':'undo'}]},open(plan,'w'),separators=(',',':'))
PY
cp "$root/crlf.md" "$root/crlf-before.md"
$binary inspect "$root/crlf.md" --format json >"$root/crlf-inspect.json"
$binary apply "$root/crlf.md" --plan "$root/crlf-plan.json" --write \
  --format json >"$root/crlf-result.json"
cmp "$root/crlf.md" "$root/crlf-before.md"
python - "$root/crlf-before.md" "$root/crlf-inspect.json" "$root/crlf-result.json" <<'PY'
import json,sys
data=open(sys.argv[1],'rb').read(); inspect=json.load(open(sys.argv[2])); result=json.load(open(sys.argv[3]))
assert inspect['text'].encode()==data and result['text'].encode()==data
assert result['changed'] is False and result['wrote'] is False
PY

: >"$root/empty.md"
$binary inspect "$root/empty.md" --format json | python -c '
import json,sys
value=json.load(sys.stdin)
assert value["sourceBytes"]==0 and value["text"]==""
'

python - "$source_file" "$root/edit-plan.json" <<'PY'
import hashlib,json,sys
source,plan=sys.argv[1:]
data=open(source,'rb').read(); start=data.index(b'Title')
value={
 'schema':'synapse.editor.plan/v1',
 'baseSha256':hashlib.sha256(data).hexdigest(),
 'operations':[
  {'op':'replace','startByte':start,'endByte':start+5,'text':'Knowledge'},
  {'op':'replace','startByte':len(data)+4,'endByte':len(data)+4,'text':'\nTail [[New]].\n'},
  {'op':'undo'},
  {'op':'redo'}
 ]
}
json.dump(value,open(plan,'w'),ensure_ascii=False,separators=(',',':'))
PY

$binary apply "$source_file" --plan "$root/edit-plan.json" --format json \
  >"$root/preview.json"
cmp "$source_file" "$root/original.md"
python - "$root/preview.json" <<'PY'
import hashlib,json,sys
value=json.load(open(sys.argv[1])); text=value['text'].encode()
assert set(value)=={
 'schema','baseSha256','resultSha256','baseBytes','resultBytes',
 'changed','wrote','summary','text'}
assert value['schema']=='synapse.editor.result/v1'
assert value['changed'] is True and value['wrote'] is False
assert value['resultSha256']==hashlib.sha256(text).hexdigest()
assert value['resultBytes']==len(text)
assert '# Knowledge' in value['text'] and 'Tail [[New]].' in value['text']
assert 'future: !unknown tagged-value' in value['text']
assert 'opaque::<syntax>' in value['text']
assert value['summary']=={
 'operations':4,'replacements':2,'undos':1,'redos':1,
 'undoDepth':2,'redoDepth':0}
PY

$binary apply "$source_file" --plan "$root/edit-plan.json" --write --format json \
  >"$root/written.json"
python - "$source_file" "$root/preview.json" "$root/written.json" <<'PY'
import json,stat,sys
source,preview_path,written_path=sys.argv[1:]
preview=json.load(open(preview_path)); written=json.load(open(written_path))
assert written['wrote'] is True and written['changed'] is True
assert written['text']==preview['text']
assert open(source,encoding='utf-8').read()==preview['text']
assert stat.S_IMODE(__import__('os').stat(source).st_mode)==0o640
PY
! find "$root" -maxdepth 1 -name '.synapse-editor-*.tmp' | grep -q .

# The stale original plan is a typed conflict and never changes the source.
cp "$source_file" "$root/before-stale.md"
set +e
$binary apply "$source_file" --plan "$root/edit-plan.json" --write \
  >"$root/stale.out" 2>"$root/stale.err"
status=$?
set -e
[[ $status == 3 ]]
grep -Fq 'conflict: plan base SHA-256 does not match source' "$root/stale.err"
cmp "$source_file" "$root/before-stale.md"

# A replace followed by undo is byte-identical and --write avoids inode churn.
python - "$source_file" "$root/noop-plan.json" <<'PY'
import hashlib,json,sys
data=open(sys.argv[1],'rb').read()
json.dump({'schema':'synapse.editor.plan/v1',
 'baseSha256':hashlib.sha256(data).hexdigest(),
 'operations':[{'op':'replace','startByte':0,'endByte':0,'text':'temporary'},
               {'op':'undo'}]},open(sys.argv[2],'w'),separators=(',',':'))
PY
inode_before=$(stat -c %i "$source_file")
$binary apply "$source_file" --plan "$root/noop-plan.json" --write --format json \
  >"$root/noop.json"
inode_after=$(stat -c %i "$source_file")
[[ $inode_before == "$inode_after" ]]
python - "$root/noop.json" <<'PY'
import json,sys
value=json.load(open(sys.argv[1]))
assert value['changed'] is False and value['wrote'] is False
assert value['summary']['undoDepth']==0 and value['summary']['redoDepth']==1
PY

# Byte ranges cannot split UTF-8 code points.
python - "$source_file" "$root/split-plan.json" <<'PY'
import hashlib,json,sys
data=open(sys.argv[1],'rb').read(); continuation=data.index('é'.encode())+1
json.dump({'schema':'synapse.editor.plan/v1',
 'baseSha256':hashlib.sha256(data).hexdigest(),
 'operations':[{'op':'replace','startByte':continuation,
                'endByte':continuation,'text':'x'}]},open(sys.argv[2],'w'),separators=(',',':'))
PY
if $binary apply "$source_file" --plan "$root/split-plan.json" >/dev/null 2>&1; then
  echo 'accepted a split UTF-8 range' >&2; exit 1
fi

# Competing writers using the same base have exactly one winner; the loser is a
# typed conflict and no exchanged original is stranded.
race_source="$root/race.md"
python - "$root/race-a.json" "$root/race-b.json" <<'PY'
import hashlib,json,sys
base=b'base\n'; digest=hashlib.sha256(base).hexdigest()
for path,text in zip(sys.argv[1:],('A\n','B\n')):
 json.dump({'schema':'synapse.editor.plan/v1','baseSha256':digest,
  'operations':[{'op':'replace','startByte':0,'endByte':len(base),'text':text}]},
  open(path,'w'),separators=(',',':'))
PY
for sequence in 1 2 3 4 5 6 7 8 9 10; do
  printf 'base\n' >"$race_source"
  $binary apply "$race_source" --plan "$root/race-a.json" --write \
    >"$root/race-a.out" 2>"$root/race-a.err" &
  first_pid=$!
  $binary apply "$race_source" --plan "$root/race-b.json" --write \
    >"$root/race-b.out" 2>"$root/race-b.err" &
  second_pid=$!
  set +e
  wait "$first_pid"; first_status=$?
  wait "$second_pid"; second_status=$?
  set -e
  if ! { [[ $first_status == 0 && $second_status == 3 ]] \
          || [[ $first_status == 3 && $second_status == 0 ]]; }; then
    echo "competing writer statuses: $first_status $second_status" >&2; exit 1
  fi
  race_value=$(cat "$race_source")
  [[ $race_value == A || $race_value == B ]]
  ! find "$root" -maxdepth 1 -name '.synapse-editor-*.tmp' | grep -q .
done

# The bounded watcher reports both pre-existing and in-window source conflicts,
# while unrelated directory events do not become false note changes.
watched="$root/watched.md"
cp "$source_file" "$watched"
old_watch_hash=$(sha256sum "$watched" | cut -d' ' -f1)
$binary watch "$watched" --base-sha256 "$old_watch_hash" --timeout-ms 0 \
  --format json >"$root/watch-unchanged.json"
$binary watch "$watched" --base-sha256 "$old_watch_hash" --timeout-ms 2000 \
  --format json >"$root/watch-changed.json" &
watch_pid=$!
sleep 0.1
printf '%s\n' 'external change' >>"$watched"
wait "$watch_pid"
$binary watch "$watched" --base-sha256 "$old_watch_hash" --timeout-ms 2000 \
  --format json >"$root/watch-stale.json"
new_watch_hash=$(sha256sum "$watched" | cut -d' ' -f1)
$binary watch "$watched" --base-sha256 "$new_watch_hash" --timeout-ms 200 \
  --format json >"$root/watch-unrelated.json" &
watch_pid=$!
sleep 0.05
printf '%s\n' unrelated >"$root/unrelated.tmp"
wait "$watch_pid"
python - "$root/watch-unchanged.json" "$root/watch-changed.json" \
         "$root/watch-stale.json" "$root/watch-unrelated.json" <<'PY'
import json,sys
values=[json.load(open(path)) for path in sys.argv[1:]]
assert all(set(v)=={'schema','baseSha256','timeoutMs','changed'} for v in values)
assert all(v['schema']=='synapse.editor.watch/v1' for v in values)
assert values[0]['changed'] is False and values[0]['timeoutMs']==0
assert values[1]['changed'] is True and values[1]['timeoutMs']==2000
assert values[2]['changed'] is True
assert values[3]['changed'] is False and values[3]['timeoutMs']==200
PY

# Creation is dry-run by default, publishes only through explicit --write, and
# returns a path-free exact receipt bound to the initial bytes.
create_content="$root/create-content.md"
printf '# Created 🚀\n\nUnknown [[future|syntax]].\n' >"$create_content"
chmod 0600 "$create_content"
$binary create "$root" 'Created note.md' --content-file "$create_content" \
  --format json >"$root/create-preview.json"
[[ ! -e "$root/Created note.md" ]]
$binary create "$root" 'Created note.md' --content-file "$create_content" \
  --write --format json >"$root/create-written.json"
python - "$root" "$create_content" "$root/create-preview.json" \
         "$root/create-written.json" <<'PY'
import hashlib,json,os,stat,sys
root,content,preview_path,written_path=sys.argv[1:]
data=open(content,'rb').read()
preview=json.load(open(preview_path)); written=json.load(open(written_path))
expected={'schema','noteId','sourceSha256','sourceBytes','mode','created'}
assert set(preview)==expected and set(written)==expected
assert preview['schema']==written['schema']=='synapse.editor.create/v1'
assert preview['noteId']==written['noteId']=='Created note.md'
assert preview['sourceSha256']==written['sourceSha256']==hashlib.sha256(data).hexdigest()
assert preview['sourceBytes']==written['sourceBytes']==len(data)
assert preview['mode']==written['mode']==0o600
assert preview['created'] is False and written['created'] is True
created=os.path.join(root,'Created note.md')
assert open(created,'rb').read()==data
st=os.stat(created)
assert stat.S_IMODE(st.st_mode)==0o600 and st.st_nlink==1
assert os.path.realpath(root) not in open(written_path).read()
PY
! find "$root" -maxdepth 2 -name '.synapse-editor-*.tmp' | grep -q .

# Existing destinations are typed conflicts and remain byte-identical.
cp "$root/Created note.md" "$root/create-before.md"
set +e
$binary create "$root" 'Created note.md' --content-file "$source_file" --write \
  >"$root/create-duplicate.out" 2>"$root/create-duplicate.err"
create_duplicate_status=$?
set -e
[[ $create_duplicate_status == 3 ]]
grep -Fq 'conflict: note already exists' "$root/create-duplicate.err"
cmp "$root/Created note.md" "$root/create-before.md"
ln -s 'Created note.md' "$root/Existing symlink.md"
ln "$root/Created note.md" "$root/Existing hardlink.md"
for target in 'Existing symlink.md' 'Existing hardlink.md'; do
  set +e
  $binary create "$root" "$target" --content-file "$source_file" --write \
    >/dev/null 2>"$root/create-existing.err"
  create_existing_status=$?
  set -e
  [[ $create_existing_status == 3 ]]
done
cmp "$root/Created note.md" "$root/create-before.md"
rm "$root/Existing symlink.md" "$root/Existing hardlink.md"

# Existing nested parents are supported, while missing, symlinked and unsafe
# parents fail without publishing outside the vault.
mkdir -m 0700 "$root/folder"
$binary create "$root" 'folder/Nested.md' --content-file "$create_content" \
  --write --format json >"$root/create-nested.json"
cmp "$create_content" "$root/folder/Nested.md"
ln -s folder "$root/folder-link"
mkdir -m 0700 "$root/.obsidian"
for note in '../escape.md' '/absolute.md' 'a//b.md' './dot.md' '.hidden.md' \
            '.obsidian/Hidden.md' 'missing-extension' 'missing/Parent.md' \
            'folder-link/Escape.md'; do
  set +e
  $binary create "$root" "$note" --content-file "$create_content" --write \
    >/dev/null 2>"$root/create-invalid.err"
  create_invalid_status=$?
  set -e
  [[ $create_invalid_status == 1 ]]
done
[[ ! -e "$root/escape.md" && ! -e /absolute.md \
   && ! -e "$root/.hidden.md" && ! -e "$root/.obsidian/Hidden.md" ]]
rmdir "$root/.obsidian"
mkdir -m 0700 "$root/public-create"
chmod 0777 "$root/public-create"
if $binary create "$root" 'public-create/Public.md' \
     --content-file "$create_content" --write >/dev/null 2>&1; then
  echo 'created a note in a public parent' >&2; exit 1
fi
chmod 0700 "$root/public-create"
rmdir "$root/public-create"
rm "$root/folder-link"

# Content authority must itself be an owned one-link regular file in a private
# parent; symlink, hardlink, invalid UTF-8, NUL and oversized content fail.
ln -s create-content.md "$root/content-link"
if $binary create "$root" 'Symlink content.md' --content-file "$root/content-link" \
   --write >/dev/null 2>&1; then
  echo 'followed create content symlink' >&2; exit 1
fi
ln "$create_content" "$root/content-hardlink"
if $binary create "$root" 'Hardlink content.md' --content-file "$create_content" \
   --write >/dev/null 2>&1; then
  echo 'accepted multiply linked create content' >&2; exit 1
fi
rm "$root/content-hardlink" "$root/content-link"
printf '\303(' >"$root/create-invalid-utf8"
printf 'a\0b' >"$root/create-nul"
truncate -s $((16 * 1024 * 1024 + 1)) "$root/create-oversize"
for content in "$root/create-invalid-utf8" "$root/create-nul" \
               "$root/create-oversize"; do
  if $binary create "$root" 'Invalid content.md' --content-file "$content" \
     --write >/dev/null 2>&1; then
    echo "accepted invalid create content: $content" >&2; exit 1
  fi
done
[[ ! -e "$root/Invalid content.md" ]]

# Shell-looking IDs stay inert direct arguments.
hostile_create='create;touch CREATE_PWNED.md'
$binary create "$root" "$hostile_create" --content-file "$create_content" \
  --write --format json >"$root/create-hostile.json"
[[ -f "$root/$hostile_create" && ! -e CREATE_PWNED && ! -e "$root/CREATE_PWNED" ]]

# RENAME_NOREPLACE gives exactly one winner to competing creators and never
# strands a private publication temporary.
printf 'creator A\n' >"$root/create-a"
printf 'creator B\n' >"$root/create-b"
chmod 0600 "$root/create-a" "$root/create-b"
for sequence in 1 2 3 4 5 6 7 8 9 10; do
  rm -f "$root/Race.md"
  $binary create "$root" Race.md --content-file "$root/create-a" --write \
    >"$root/create-a.out" 2>"$root/create-a.err" &
  first_pid=$!
  $binary create "$root" Race.md --content-file "$root/create-b" --write \
    >"$root/create-b.out" 2>"$root/create-b.err" &
  second_pid=$!
  set +e
  wait "$first_pid"; first_status=$?
  wait "$second_pid"; second_status=$?
  set -e
  if ! { [[ $first_status == 0 && $second_status == 3 ]] \
          || [[ $first_status == 3 && $second_status == 0 ]]; }; then
    echo "competing creator statuses: $first_status $second_status" >&2; exit 1
  fi
  race_value=$(cat "$root/Race.md")
  [[ $race_value == 'creator A' || $race_value == 'creator B' ]]
  [[ $(stat -c %a "$root/Race.md") == 600 ]]
  ! find "$root" -maxdepth 2 -name '.synapse-editor-*.tmp' | grep -q .
done

# Create contracts and human presentation remain deterministic en_US/neutral.
LC_ALL=C.UTF-8 $binary create "$root" 'Locale preview.md' \
  --content-file "$create_content" --format json >"$root/create-locale-c.json"
LC_ALL=it_IT.UTF-8 $binary create "$root" 'Locale preview.md' \
  --content-file "$create_content" --format json >"$root/create-locale-it.json"
cmp "$root/create-locale-c.json" "$root/create-locale-it.json"

# Rename is dry-run by default and moves the verified source inode atomically
# only after explicit --write. The receipt is path-free and content-bound.
mkdir -m 0700 "$root/rename-source" "$root/rename-destination"
rename_source="$root/rename-source/Original.md"
printf '# Rename 🚀\n\nOpaque [[Old target]].\n' >"$rename_source"
chmod 0640 "$rename_source"
rename_hash=$(sha256sum "$rename_source" | cut -d' ' -f1)
rename_inode=$(stat -c %i "$rename_source")
$binary rename "$root" rename-source/Original.md \
  rename-destination/Renamed.md --base-sha256 "$rename_hash" --format json \
  >"$root/rename-preview.json"
[[ -f $rename_source && ! -e $root/rename-destination/Renamed.md ]]
$binary rename "$root" rename-source/Original.md \
  rename-destination/Renamed.md --base-sha256 "$rename_hash" --write \
  --format json >"$root/rename-written.json"
python - "$root" "$root/rename-preview.json" "$root/rename-written.json" <<'PY'
import hashlib,json,os,stat,sys
root,preview_path,written_path=sys.argv[1:]
preview=json.load(open(preview_path)); written=json.load(open(written_path))
expected={'schema','sourceNoteId','destinationNoteId','sourceSha256','sourceBytes','renamed'}
assert set(preview)==expected and set(written)==expected
assert preview['schema']==written['schema']=='synapse.editor.rename/v1'
assert preview['sourceNoteId']==written['sourceNoteId']=='rename-source/Original.md'
assert preview['destinationNoteId']==written['destinationNoteId']=='rename-destination/Renamed.md'
target=os.path.join(root,'rename-destination/Renamed.md'); data=open(target,'rb').read()
assert preview['sourceSha256']==written['sourceSha256']==hashlib.sha256(data).hexdigest()
assert preview['sourceBytes']==written['sourceBytes']==len(data)
assert preview['renamed'] is False and written['renamed'] is True
assert os.path.realpath(root) not in open(written_path).read()
PY
rename_target="$root/rename-destination/Renamed.md"
[[ ! -e $rename_source && -f $rename_target ]]
[[ $(stat -c %i "$rename_target") == "$rename_inode" ]]
[[ $(stat -c %a "$rename_target") == 640 ]]

# Stale bases and every existing destination type are typed conflicts. Neither
# the source nor destination is changed and no backlink/source rewriting occurs.
cp "$rename_target" "$root/rename-before.md"
set +e
$binary rename "$root" rename-destination/Renamed.md Stale.md \
  --base-sha256 "$(printf '%064d' 0)" --write \
  >"$root/rename-stale.out" 2>"$root/rename-stale.err"
rename_stale_status=$?
set -e
[[ $rename_stale_status == 3 ]]
grep -Fq 'conflict: source SHA-256 does not match rename base' \
  "$root/rename-stale.err"
cmp "$rename_target" "$root/rename-before.md"
printf 'occupied\n' >"$root/Occupied.md"
ln -s Occupied.md "$root/Occupied-link.md"
ln "$root/Occupied.md" "$root/Occupied-hardlink.md"
mkdir -m 0700 "$root/Occupied-directory.md"
for target in Occupied.md Occupied-link.md Occupied-hardlink.md \
              Occupied-directory.md; do
  set +e
  $binary rename "$root" rename-destination/Renamed.md "$target" \
    --base-sha256 "$rename_hash" --write >/dev/null \
    2>"$root/rename-existing.err"
  rename_existing_status=$?
  set -e
  [[ $rename_existing_status == 3 ]]
  cmp "$rename_target" "$root/rename-before.md"
done
rm "$root/Occupied-link.md" "$root/Occupied-hardlink.md" \
   "$root/Occupied.md"
rmdir "$root/Occupied-directory.md"

# Invalid, hidden, missing-parent and symlink-parent IDs fail without moving the
# source. Shell-looking IDs remain inert direct arguments.
ln -s rename-source "$root/rename-parent-link"
for destination in '../escape.md' '/absolute.md' 'a//b.md' './dot.md' \
                   '.hidden.md' '.obsidian/Hidden.md' 'missing-extension' \
                   'missing/Parent.md' 'rename-parent-link/Escape.md' \
                   'rename-destination/Renamed.md'; do
  set +e
  $binary rename "$root" rename-destination/Renamed.md "$destination" \
    --base-sha256 "$rename_hash" --write >/dev/null \
    2>"$root/rename-invalid.err"
  rename_invalid_status=$?
  set -e
  if [[ $destination == rename-destination/Renamed.md ]]; then
    [[ $rename_invalid_status == 1 ]]
  else
    [[ $rename_invalid_status == 1 ]]
  fi
done
rm "$root/rename-parent-link"
hostile_rename='rename;touch RENAME_PWNED.md'
$binary rename "$root" rename-destination/Renamed.md "$hostile_rename" \
  --base-sha256 "$rename_hash" --write --format json \
  >"$root/rename-hostile.json"
[[ -f "$root/$hostile_rename" && ! -e RENAME_PWNED \
   && ! -e "$root/RENAME_PWNED" ]]
rename_target="$root/$hostile_rename"

# Two concurrent destinations for one source have one winner. A second race
# proves that two sources cannot replace the same destination.
for sequence in 1 2 3 4 5 6 7 8 9 10; do
  rm -f "$root/Rename-A.md" "$root/Rename-B.md" "$root/Rename-race.md"
  printf 'rename race\n' >"$root/Rename-race.md"
  race_hash=$(sha256sum "$root/Rename-race.md" | cut -d' ' -f1)
  $binary rename "$root" Rename-race.md Rename-A.md \
    --base-sha256 "$race_hash" --write >"$root/rename-a.out" \
    2>"$root/rename-a.err" & first_pid=$!
  $binary rename "$root" Rename-race.md Rename-B.md \
    --base-sha256 "$race_hash" --write >"$root/rename-b.out" \
    2>"$root/rename-b.err" & second_pid=$!
  set +e
  wait "$first_pid"; first_status=$?
  wait "$second_pid"; second_status=$?
  set -e
  if ! { [[ $first_status == 0 && $second_status == 3 ]] \
          || [[ $first_status == 3 && $second_status == 0 ]]; }; then
    echo "competing rename statuses: $first_status $second_status" >&2; exit 1
  fi
  [[ ! -e $root/Rename-race.md ]]
  winner_count=0
  [[ -f $root/Rename-A.md ]] && winner_count=$((winner_count + 1))
  [[ -f $root/Rename-B.md ]] && winner_count=$((winner_count + 1))
  [[ $winner_count == 1 ]]

  rm -f "$root/Common.md" "$root/Source-A.md" "$root/Source-B.md"
  printf 'same destination\n' >"$root/Source-A.md"
  cp "$root/Source-A.md" "$root/Source-B.md"
  common_hash=$(sha256sum "$root/Source-A.md" | cut -d' ' -f1)
  $binary rename "$root" Source-A.md Common.md --base-sha256 "$common_hash" \
    --write >"$root/common-a.out" 2>"$root/common-a.err" & first_pid=$!
  $binary rename "$root" Source-B.md Common.md --base-sha256 "$common_hash" \
    --write >"$root/common-b.out" 2>"$root/common-b.err" & second_pid=$!
  set +e
  wait "$first_pid"; first_status=$?
  wait "$second_pid"; second_status=$?
  set -e
  if ! { [[ $first_status == 0 && $second_status == 3 ]] \
          || [[ $first_status == 3 && $second_status == 0 ]]; }; then
    echo "shared destination statuses: $first_status $second_status" >&2; exit 1
  fi
  [[ -f $root/Common.md ]]
  loser_count=0
  [[ -f $root/Source-A.md ]] && loser_count=$((loser_count + 1))
  [[ -f $root/Source-B.md ]] && loser_count=$((loser_count + 1))
  [[ $loser_count == 1 ]]
done

# Rename presentation and contract bytes are locale-neutral.
printf 'locale rename\n' >"$root/Locale-rename.md"
locale_rename_hash=$(sha256sum "$root/Locale-rename.md" | cut -d' ' -f1)
LC_ALL=C.UTF-8 $binary rename "$root" Locale-rename.md Locale-target.md \
  --base-sha256 "$locale_rename_hash" --format json \
  >"$root/rename-locale-c.json"
LC_ALL=it_IT.UTF-8 $binary rename "$root" Locale-rename.md Locale-target.md \
  --base-sha256 "$locale_rename_hash" --format json \
  >"$root/rename-locale-it.json"
cmp "$root/rename-locale-c.json" "$root/rename-locale-it.json"

# Attachment import accepts bounded binary bytes, previews by default, requires
# a source digest for writes, and publishes private files without replacement.
mkdir -m 0700 "$root/attachments" "$root/attachment-source"
python - "$root/attachment-source/diagram.bin" <<'PY'
import sys
open(sys.argv[1],'wb').write(b'\x00\xff\x89PNG\r\nopaque\x00payload')
PY
chmod 0600 "$root/attachment-source/diagram.bin"
attachment_hash=$(sha256sum "$root/attachment-source/diagram.bin" | cut -d' ' -f1)
$binary import-attachment "$root" attachments/diagram.bin \
  --source-file "$root/attachment-source/diagram.bin" \
  --source-sha256 "$attachment_hash" --collision fail --format json \
  >"$root/attachment-preview.json"
[[ ! -e $root/attachments/diagram.bin ]]
$binary import-attachment "$root" attachments/diagram.bin \
  --source-file "$root/attachment-source/diagram.bin" \
  --source-sha256 "$attachment_hash" --collision fail --write --format json \
  >"$root/attachment-written.json"
python - "$root" "$root/attachment-source/diagram.bin" \
         "$root/attachment-preview.json" "$root/attachment-written.json" <<'PY'
import hashlib,json,os,stat,sys
root,source,preview_path,written_path=sys.argv[1:]
data=open(source,'rb').read(); preview=json.load(open(preview_path)); written=json.load(open(written_path))
expected={'schema','attachmentId','sourceSha256','sourceBytes','mode','collision','imported','deduplicated'}
assert set(preview)==expected and set(written)==expected
assert preview['schema']==written['schema']=='synapse.editor.attachment-import/v1'
assert preview['attachmentId']==written['attachmentId']=='attachments/diagram.bin'
assert preview['sourceSha256']==written['sourceSha256']==hashlib.sha256(data).hexdigest()
assert preview['sourceBytes']==written['sourceBytes']==len(data)
assert preview['mode']==written['mode']==0o600 and preview['collision']==written['collision']=='fail'
assert preview['imported'] is False and preview['deduplicated'] is False
assert written['imported'] is True and written['deduplicated'] is False
target=os.path.join(root,'attachments/diagram.bin')
assert open(target,'rb').read()==data
status=os.stat(target)
assert stat.S_IMODE(status.st_mode)==0o600 and status.st_nlink==1
assert os.path.realpath(root) not in open(written_path).read()
PY
! find "$root" -maxdepth 3 -name '.synapse-editor-*.tmp' | grep -q .

# Deduplication succeeds only for an exact existing private one-link file;
# fail policy and different bytes remain typed no-overwrite conflicts.
$binary import-attachment "$root" attachments/diagram.bin \
  --source-file "$root/attachment-source/diagram.bin" \
  --source-sha256 "$attachment_hash" --collision deduplicate --write --format json \
  >"$root/attachment-deduplicated.json"
python - "$root/attachment-deduplicated.json" <<'PY'
import json,sys
value=json.load(open(sys.argv[1]))
assert value['collision']=='deduplicate'
assert value['imported'] is False and value['deduplicated'] is True
PY
set +e
$binary import-attachment "$root" attachments/diagram.bin \
  --source-file "$root/attachment-source/diagram.bin" \
  --source-sha256 "$attachment_hash" --collision fail --write \
  >"$root/attachment-conflict.out" 2>"$root/attachment-conflict.err"
attachment_conflict_status=$?
set -e
[[ $attachment_conflict_status == 3 ]]
grep -Fq 'conflict: attachment destination already exists' \
  "$root/attachment-conflict.err"
printf 'different bytes\n' >"$root/attachment-source/different.bin"
chmod 0600 "$root/attachment-source/different.bin"
different_hash=$(sha256sum "$root/attachment-source/different.bin" | cut -d' ' -f1)
set +e
$binary import-attachment "$root" attachments/diagram.bin \
  --source-file "$root/attachment-source/different.bin" \
  --source-sha256 "$different_hash" --collision deduplicate --write \
  >/dev/null 2>"$root/attachment-different.err"
attachment_different_status=$?
set -e
[[ $attachment_different_status == 3 ]]
cmp "$root/attachment-source/diagram.bin" "$root/attachments/diagram.bin"
cp "$root/attachment-source/diagram.bin" "$root/attachments/unsafe-mode.bin"
chmod 0644 "$root/attachments/unsafe-mode.bin"
ln -s diagram.bin "$root/attachments/existing-link.bin"
cp "$root/attachment-source/diagram.bin" "$root/attachments/existing-hard.bin"
ln "$root/attachments/existing-hard.bin" \
   "$root/attachments/existing-hard-alias.bin"
mkdir -m 0700 "$root/attachments/existing-directory.bin"
for target in unsafe-mode.bin existing-link.bin existing-hard.bin \
              existing-directory.bin; do
  set +e
  $binary import-attachment "$root" "attachments/$target" \
    --source-file "$root/attachment-source/diagram.bin" \
    --source-sha256 "$attachment_hash" --collision deduplicate --write \
    >/dev/null 2>"$root/attachment-unsafe-existing.err"
  attachment_unsafe_status=$?
  set -e
  [[ $attachment_unsafe_status == 3 ]]
done
rm "$root/attachments/unsafe-mode.bin" "$root/attachments/existing-link.bin" \
   "$root/attachments/existing-hard.bin" \
   "$root/attachments/existing-hard-alias.bin"
rmdir "$root/attachments/existing-directory.bin"

# Unsafe attachment identities, parents and source authorities fail closed.
ln -s attachments "$root/attachments-link"
mkdir -m 0700 "$root/.obsidian"
for attachment in '../escape.bin' '/absolute.bin' 'a//b.bin' './dot.bin' \
                  '.hidden.bin' '.obsidian/Hidden.bin' 'note.md' 'NOTE.MD' \
                  'missing/Parent.bin' 'attachments-link/Escape.bin' \
                  'trailing.bin/'; do
  set +e
  $binary import-attachment "$root" "$attachment" \
    --source-file "$root/attachment-source/diagram.bin" \
    --source-sha256 "$attachment_hash" --collision fail --write \
    >/dev/null 2>"$root/attachment-invalid.err"
  attachment_invalid_status=$?
  set -e
  [[ $attachment_invalid_status == 1 ]]
done
[[ ! -e $root/escape.bin && ! -e /absolute.bin \
   && ! -e $root/.hidden.bin && ! -e $root/.obsidian/Hidden.bin ]]
rm "$root/attachments-link"
rmdir "$root/.obsidian"
mkdir -m 0700 "$root/public-attachments"
chmod 0777 "$root/public-attachments"
if $binary import-attachment "$root" public-attachments/Public.bin \
   --source-file "$root/attachment-source/diagram.bin" \
   --source-sha256 "$attachment_hash" --collision fail --write \
   >/dev/null 2>&1; then
  echo 'imported attachment into an unsafe parent' >&2; exit 1
fi
chmod 0700 "$root/public-attachments"
rmdir "$root/public-attachments"
set +e
$binary import-attachment "$root" attachments/stale.bin \
  --source-file "$root/attachment-source/diagram.bin" \
  --source-sha256 "$(printf '%064d' 0)" --collision fail --write \
  >/dev/null 2>"$root/attachment-stale.err"
attachment_stale_status=$?
set -e
[[ $attachment_stale_status == 3 ]]
ln -s diagram.bin "$root/attachment-source/source-link"
ln "$root/attachment-source/diagram.bin" "$root/attachment-source/source-hardlink"
for source in "$root/attachment-source/source-link" \
              "$root/attachment-source/diagram.bin"; do
  if $binary import-attachment "$root" attachments/rejected.bin \
     --source-file "$source" --source-sha256 "$attachment_hash" \
     --collision fail --write >/dev/null 2>&1; then
    echo "accepted unsafe attachment source: $source" >&2; exit 1
  fi
done
rm "$root/attachment-source/source-link" \
   "$root/attachment-source/source-hardlink"
chmod 0777 "$root/attachment-source"
if $binary import-attachment "$root" attachments/public-source.bin \
   --source-file "$root/attachment-source/diagram.bin" \
   --source-sha256 "$attachment_hash" --collision fail --write \
   >/dev/null 2>&1; then
  echo 'accepted attachment source in an unsafe parent' >&2; exit 1
fi
chmod 0700 "$root/attachment-source"
truncate -s $((64 * 1024 * 1024 + 1)) "$root/attachment-source/oversize.bin"
if $binary import-attachment "$root" attachments/oversize.bin \
   --source-file "$root/attachment-source/oversize.bin" \
   --source-sha256 "$attachment_hash" --collision fail --write \
   >/dev/null 2>&1; then
  echo 'accepted oversized attachment source' >&2; exit 1
fi

hostile_attachment='attachment;touch ATTACHMENT_PWNED.bin'
$binary import-attachment "$root" "$hostile_attachment" \
  --source-file "$root/attachment-source/diagram.bin" \
  --source-sha256 "$attachment_hash" --collision fail --write --format json \
  >"$root/attachment-hostile.json"
[[ -f "$root/$hostile_attachment" && ! -e ATTACHMENT_PWNED \
   && ! -e "$root/ATTACHMENT_PWNED" ]]

# Concurrent fail-policy imports have one winner. Concurrent deduplicate imports
# of identical bytes converge without overwrite or temporary artifacts.
for sequence in 1 2 3 4 5 6 7 8 9 10; do
  rm -f "$root/attachments/Race.bin"
  $binary import-attachment "$root" attachments/Race.bin \
    --source-file "$root/attachment-source/diagram.bin" \
    --source-sha256 "$attachment_hash" --collision fail --write \
    >"$root/attachment-race-a.out" 2>"$root/attachment-race-a.err" & first_pid=$!
  $binary import-attachment "$root" attachments/Race.bin \
    --source-file "$root/attachment-source/diagram.bin" \
    --source-sha256 "$attachment_hash" --collision fail --write \
    >"$root/attachment-race-b.out" 2>"$root/attachment-race-b.err" & second_pid=$!
  set +e
  wait "$first_pid"; first_status=$?
  wait "$second_pid"; second_status=$?
  set -e
  if ! { [[ $first_status == 0 && $second_status == 3 ]] \
          || [[ $first_status == 3 && $second_status == 0 ]]; }; then
    echo "attachment fail-race statuses: $first_status $second_status" >&2; exit 1
  fi
  cmp "$root/attachment-source/diagram.bin" "$root/attachments/Race.bin"
  rm "$root/attachments/Race.bin"
  $binary import-attachment "$root" attachments/Race.bin \
    --source-file "$root/attachment-source/diagram.bin" \
    --source-sha256 "$attachment_hash" --collision deduplicate --write \
    --format json >"$root/attachment-dedup-a.out" \
    2>"$root/attachment-dedup-a.err" & first_pid=$!
  $binary import-attachment "$root" attachments/Race.bin \
    --source-file "$root/attachment-source/diagram.bin" \
    --source-sha256 "$attachment_hash" --collision deduplicate --write \
    --format json >"$root/attachment-dedup-b.out" \
    2>"$root/attachment-dedup-b.err" & second_pid=$!
  wait "$first_pid"; wait "$second_pid"
  python - "$root/attachment-dedup-a.out" \
           "$root/attachment-dedup-b.out" <<'PY'
import json,sys
values=[json.load(open(path)) for path in sys.argv[1:]]
assert sum(v['imported'] for v in values)==1
assert sum(v['deduplicated'] for v in values)==1
PY
  cmp "$root/attachment-source/diagram.bin" "$root/attachments/Race.bin"
  ! find "$root" -maxdepth 3 -name '.synapse-editor-*.tmp' | grep -q .
done

LC_ALL=C.UTF-8 $binary import-attachment "$root" attachments/locale.bin \
  --source-file "$root/attachment-source/diagram.bin" --collision fail \
  --format json >"$root/attachment-locale-c.json"
LC_ALL=it_IT.UTF-8 $binary import-attachment "$root" attachments/locale.bin \
  --source-file "$root/attachment-source/diagram.bin" --collision fail \
  --format json >"$root/attachment-locale-it.json"
cmp "$root/attachment-locale-c.json" "$root/attachment-locale-it.json"

# Exact contracts reject unknown operations, extra fields and plan symlinks.
python - "$source_file" "$root/invalid-plan.json" "$root/extra-plan.json" <<'PY'
import hashlib,json,sys
source,invalid,extra=sys.argv[1:]; digest=hashlib.sha256(open(source,'rb').read()).hexdigest()
json.dump({'schema':'synapse.editor.plan/v1','baseSha256':digest,
 'operations':[{'op':'execute'}]},open(invalid,'w'),separators=(',',':'))
json.dump({'schema':'synapse.editor.plan/v1','baseSha256':digest,
 'operations':[],'extra':True},open(extra,'w'),separators=(',',':'))
PY
for plan in "$root/invalid-plan.json" "$root/extra-plan.json"; do
  if $binary apply "$source_file" --plan "$plan" >/dev/null 2>&1; then
    echo "accepted invalid plan: $plan" >&2; exit 1
  fi
done
ln -s invalid-plan.json "$root/plan-link.json"
if $binary apply "$source_file" --plan "$root/plan-link.json" >/dev/null 2>&1; then
  echo 'followed plan symlink' >&2; exit 1
fi

# Shell-looking operands remain data and never execute.
hostile="$root/note;touch PWNED.md"
cp "$source_file" "$hostile"
$binary inspect "$hostile" --format json >/dev/null
[[ ! -e PWNED && ! -e "$root/PWNED" ]]

# Source, plan and writable-parent bounds fail closed.
truncate -s $((16 * 1024 * 1024 + 1)) "$root/oversize.md"
if $binary inspect "$root/oversize.md" >/dev/null 2>&1; then
  echo 'accepted oversized source' >&2; exit 1
fi
truncate -s $((8 * 1024 * 1024 + 1)) "$root/oversize-plan.json"
if $binary apply "$source_file" --plan "$root/oversize-plan.json" >/dev/null 2>&1; then
  echo 'accepted oversized plan' >&2; exit 1
fi
python - "$source_file" "$root/too-many-operations.json" <<'PY'
import hashlib,json,sys
data=open(sys.argv[1],'rb').read()
json.dump({'schema':'synapse.editor.plan/v1','baseSha256':hashlib.sha256(data).hexdigest(),
 'operations':[{'op':'undo'} for _ in range(4097)]},open(sys.argv[2],'w'),separators=(',',':'))
PY
if $binary apply "$source_file" --plan "$root/too-many-operations.json" \
   >/dev/null 2>&1; then
  echo 'accepted operation count beyond bound' >&2; exit 1
fi
mkdir "$root/public"
chmod 0777 "$root/public"
cp "$source_file" "$root/public/note.md"
if $binary inspect "$root/public/note.md" >/dev/null 2>&1; then
  echo 'accepted group/world-writable parent' >&2; exit 1
fi

# CLI and JSON presentation are locale-neutral.
LC_ALL=C.UTF-8 $binary inspect "$source_file" --format json >"$root/locale-c.json"
LC_ALL=it_IT.UTF-8 $binary inspect "$source_file" --format json >"$root/locale-it.json"
cmp "$root/locale-c.json" "$root/locale-it.json"
LC_ALL=C.UTF-8 $binary apply "$source_file" --plan "$root/noop-plan.json" \
  --format json >"$root/apply-locale-c.json"
LC_ALL=it_IT.UTF-8 $binary apply "$source_file" --plan "$root/noop-plan.json" \
  --format json >"$root/apply-locale-it.json"
cmp "$root/apply-locale-c.json" "$root/apply-locale-it.json"
LC_ALL=C.UTF-8 $binary watch "$source_file" \
  --base-sha256 "$(sha256sum "$source_file" | cut -d' ' -f1)" --timeout-ms 0 \
  --format json >"$root/watch-locale-c.json"
LC_ALL=it_IT.UTF-8 $binary watch "$source_file" \
  --base-sha256 "$(sha256sum "$source_file" | cut -d' ' -f1)" --timeout-ms 0 \
  --format json >"$root/watch-locale-it.json"
cmp "$root/watch-locale-c.json" "$root/watch-locale-it.json"

# Unsupported argv and duplicate mutation flags fail as usage errors.
set +e
$binary inspect "$source_file" --format yaml >/dev/null 2>&1
inspect_status=$?
$binary apply "$source_file" --plan "$root/noop-plan.json" --write --write \
  >/dev/null 2>&1
apply_status=$?
$binary watch "$source_file" --base-sha256 "$(sha256sum "$source_file" | cut -d' ' -f1)" \
  --timeout-ms 30001 >/dev/null 2>&1
watch_status=$?
$binary create "$root" Usage.md --content-file "$create_content" \
  --write --write >/dev/null 2>&1
create_write_status=$?
$binary create "$root" Usage.md --content-file "$create_content" \
  --content-file "$create_content" >/dev/null 2>&1
create_content_status=$?
$binary rename "$root" Locale-rename.md Locale-target.md \
  --base-sha256 "$locale_rename_hash" --write --write >/dev/null 2>&1
rename_write_status=$?
$binary rename "$root" Locale-rename.md Locale-target.md \
  --base-sha256 "$locale_rename_hash" --base-sha256 "$locale_rename_hash" \
  >/dev/null 2>&1
rename_hash_status=$?
$binary import-attachment "$root" attachments/usage.bin \
  --source-file "$root/attachment-source/diagram.bin" --collision fail \
  --write >/dev/null 2>&1
attachment_missing_hash_status=$?
$binary import-attachment "$root" attachments/usage.bin \
  --source-file "$root/attachment-source/diagram.bin" \
  --source-sha256 "$attachment_hash" --collision fail --collision deduplicate \
  >/dev/null 2>&1
attachment_collision_status=$?
$binary import-attachment "$root" attachments/usage.bin \
  --source-file "$root/attachment-source/diagram.bin" \
  --source-file "$root/attachment-source/diagram.bin" --collision fail \
  >/dev/null 2>&1
attachment_source_status=$?
set -e
[[ $inspect_status == 2 && $apply_status == 2 && $watch_status == 2 \
   && $create_write_status == 2 && $create_content_status == 2 \
   && $rename_write_status == 2 && $rename_hash_status == 2 \
   && $attachment_missing_hash_status == 2 \
   && $attachment_collision_status == 2 && $attachment_source_status == 2 ]]

echo 'synapse-editor CLI tests: PASS'
