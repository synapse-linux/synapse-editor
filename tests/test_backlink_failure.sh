#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail

binary=${1:?synapse-editor binary required}
root=$(mktemp -d /tmp/synapse-backlink-failure.XXXXXX)
trap 'rm -rf "$root"' EXIT
chmod 0700 "$root"
mkdir -m 0700 "$root/vault"
printf 'A -> Old target\n' >"$root/vault/A.md"
printf 'B -> Old target\n' >"$root/vault/B.md"
chmod 0600 "$root/vault/A.md" "$root/vault/B.md"
python3 - "$root/vault" "$root/plan.json" <<'PY'
import hashlib,json,os,sys
vault,plan=sys.argv[1:]
files=[]
for name in ('A.md','B.md'):
 data=open(os.path.join(vault,name),'rb').read(); start=data.index(b'Old target')
 files.append({'noteId':name,'baseSha256':hashlib.sha256(data).hexdigest(),
  'baseBytes':len(data),'operations':[{'startByte':start,
  'endByte':start+len(b'Old target'),'before':'Old target','text':'New target'}]})
json.dump({'schema':'synapse.editor.backlink-rewrite-plan/v1',
 'sourceNoteId':'Old target.md','destinationNoteId':'New target.md','files':files},
 open(plan,'w'),separators=(',',':'))
PY
chmod 0600 "$root/plan.json"
cp "$root/vault/A.md" "$root/A.before"
cp "$root/vault/B.md" "$root/B.before"
cat >"$root/fail-second-exchange.c" <<'EOF'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <linux/fs.h>
#include <stdarg.h>
#include <sys/syscall.h>

typedef long (*syscall_function)(long, ...);

long syscall(long number, ...) {
    static syscall_function real_syscall;
    static unsigned rename_calls;
    if (!real_syscall) real_syscall = (syscall_function)dlsym(RTLD_NEXT, "syscall");
    va_list arguments;
    va_start(arguments, number);
    long values[5];
    for (unsigned i = 0; i < 5; ++i) values[i] = va_arg(arguments, long);
    va_end(arguments);
#ifdef SYS_renameat2
    if (number == SYS_renameat2 && ++rename_calls == 2U) {
        errno = ENOSPC;
        return -1;
    }
#endif
    return real_syscall(number, values[0], values[1], values[2],
                        values[3], values[4]);
}
EOF
cc -shared -fPIC -O2 -Wall -Wextra -Werror -o "$root/fail-second-exchange.so" \
  "$root/fail-second-exchange.c" -ldl
set +e
LD_PRELOAD="$root/fail-second-exchange.so" \
  "$binary" rewrite-backlinks "$root/vault" --plan "$root/plan.json" \
  --write --format json >"$root/failure.out" 2>"$root/failure.err"
status=$?
set -e
[[ $status == 1 ]]
grep -Fq 'publication failed and was rolled back' "$root/failure.err"
cmp "$root/vault/A.md" "$root/A.before"
cmp "$root/vault/B.md" "$root/B.before"
if find "$root/vault" -name '.synapse-editor-*.tmp' | grep -q .; then
  echo 'rollback left a transaction temporary' >&2; exit 1
fi

"$binary" rewrite-backlinks "$root/vault" --plan "$root/plan.json" \
  --write --format json >"$root/success.json"
python3 - "$root/success.json" "$root/vault/A.md" "$root/vault/B.md" <<'PY'
import json,sys
receipt=json.load(open(sys.argv[1]))
assert receipt['wrote'] is True and receipt['files']==2 and receipt['replacements']==2
assert open(sys.argv[2],'rb').read()==b'A -> New target\n'
assert open(sys.argv[3],'rb').read()==b'B -> New target\n'
PY
if find "$root/vault" -name '.synapse-editor-*.tmp' | grep -q .; then
  echo 'successful transaction left a temporary' >&2; exit 1
fi
echo 'synapse-editor backlink rollback fault injection: PASS'
