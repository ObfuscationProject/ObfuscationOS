#!/usr/bin/env bash
# Hosted x86-64 experiment. Run from the OS root under nice with a new output directory.
set -euo pipefail
umask 077
root=$PWD
src=$root/tests/libc_perf
musl=$(realpath "${1:?musl-gcc path required}")
reactor=$(realpath "${2:?PACE queue-model executable required}")
out=$(realpath -m "${3:?new scratch directory required}")
mkdir "$out"
export HOME=$out TMPDIR=$out PYTHONDONTWRITEBYTECODE=1 LC_ALL=C.UTF-8
host=/usr/bin/gcc
py=/usr/bin/python3
flags=(-O2 -Wall -Wextra -Werror)
desktop=(-ffunction-sections -fdata-sections -Wl,--gc-sections -Ilib/gui -Iapps/gui/desktop -Iapps/gui/terminal
         apps/gui/desktop/entries.c lib/gui/{canvas,utf8,fileio}.c apps/gui/terminal/{view,vt,select}.c)

for lib in m g; do
    cc=$musl
    if [[ $lib == g ]]; then cc=$host; fi
    "$cc" "${flags[@]}" -fno-builtin -pthread -static -no-pie "$src/bench.c" -o "$out/$lib"
    "$cc" -O2 -static -no-pie "$src/start.c" -o "$out/$lib-static"
    "$cc" -O2 -pie "$src/start.c" -o "$out/$lib-dynamic"
    for test in desktop damage; do
        "$cc" "${flags[@]}" -static -no-pie "$src/$test.c" "${desktop[@]}" -o "$out/$lib-$test"
    done
    "$out/$lib-damage"
    "$out/$lib-desktop" apps/gui/entries
    echo "$lib typing"
    "$py" "$src/count.py" --profile "$out/$lib.prof" "$out/$lib-desktop" typing
    size "$out/$lib-desktop"
done
"$host" "${flags[@]}" "$src/desktop.c" "${desktop[@]}" -o "$out/desk"
"$host" "${flags[@]}" -fno-builtin -shared -fPIC "$src/record.c" -o "$out/record.so"
cd "$out"
echo "musl launcher"
"$py" "$src/count.py" --profile entries.prof ./m-desktop "$root/apps/gui/entries"

# Scope the interposer to the measured child only. Descriptor 9 carries binary events.
capture() {
    local name=$1
    shift
    LD_PRELOAD=$out/record.so "$@" 9>"$name.raw" >/dev/null
}
seq 200 >lines
sed 's/1/x/g' lines >other
diff_args=(diff --no-index --no-ext-diff --no-color lines other)
capture entries ./desk "$root/apps/gui/entries"
capture typing ./desk typing
capture python "$py" -B -S -c 'import json;json.dumps([{"name": str(i),"value":i} for i in range(200)])'
if capture git /usr/bin/git "${diff_args[@]}"; then exit 1; else test "$?" = 1; fi
capture vim /usr/bin/vim -Nu NONE -n -i NONE -es lines '+%s/1/x/g' '+qa!'
capture pace "$reactor"
"$py" "$src/slots.py" ./*.raw
echo "git"
"$py" "$src/count.py" --expected 1 --profile git.prof /usr/bin/git "${diff_args[@]}"
echo "PACE"
"$py" "$src/count.py" --profile pace.prof "$reactor"
"$py" "$src/sweep.py"
