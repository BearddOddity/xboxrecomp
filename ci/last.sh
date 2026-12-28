#!/bin/bash
# last.sh OLD NEW: the new version's own test twice, then a 60 Hz vblank beside a title, quiet and with every core busy.
here=$(cd "$(dirname "$0")" && pwd); cd "$here/.."; top=$PWD
x=(-DCMAKE_BUILD_TYPE=Release -DXBOXRECOMP_BUILD_D3D8=OFF); [ "$RUNNER_OS" = Windows ] && x=(-A x64); [ "$RUNNER_OS" = macOS ] && x+=("-DOPENSSL_ROOT_DIR=$(brew --prefix openssl@3)")
m() { if [ "$RUNNER_OS" = Windows ]; then cygpath -m "$1"; else echo "$1"; fi; }
for a in "old $1" "new $2"; do set -- $a; git worktree add -q --detach "../t-$1" "$2" || exit 1
  cmake -S "$(m "$here/rest")" -B "../b-$1" "${x[@]}" "-DSRC=$(m "$(cd "../t-$1" && pwd)")" > "../$1.log" 2>&1 && cmake --build "../b-$1" --config Release -j 4 >> "../$1.log" 2>&1 || { tail -40 "../$1.log"; exit 1; }; done
exe() { find "$top/../b-$1" -type f \( -name "$2" -o -name "$2.exe" \) | head -1; }
xbe=$(m "$top/tools/conformance/test.xbe"); n=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo "$NUMBER_OF_PROCESSORS"); echo "$n cores"
lim() { local s=$1; shift; "$@" 2>/dev/null & local p=$!; ( sleep "$s"; kill -9 $p ) > /dev/null 2>&1 & local w=$!; wait $p 2>/dev/null; kill $w 2>/dev/null; wait $w 2>/dev/null; }
t=$(exe new nv2a_gpu_rest_test); rc=0
for i in 1 2; do for k in steps threads runtime; do "$t" $k "$xbe" 2>&1 | tr -d '\r' | grep -E "FAIL|closed the pages [0-9]|used|: ok"; [ "${PIPESTATUS[0]}" = 0 ] || rc=1; done; done
vb() { for c in "$@"; do echo "== $c"; RECOMP_GPU_REST=1 lim 18 "$(exe $c vb)" "$xbe" 2; done; }
echo "######## quiet"; vb old new; RECOMP_GPU_REST=1 lim 15 "$(exe new fw)" "$xbe" 1 | grep apart
echo "######## every core busy"; p=(); for i in $(seq "$n"); do (while :; do :; done) & p+=($!); done
vb old new new; RECOMP_GPU_REST=1 lim 20 "$(exe new fw)" "$xbe" 1 | grep apart; kill "${p[@]}"; exit $rc
