#!/bin/bash
# rest2.sh OLD NEW: what the sleeping GPU thread costs in two versions, quiet and with every core busy, and its own test.
here=$(cd "$(dirname "$0")" && pwd); cd "$here/.."; top=$PWD
x=(-DCMAKE_BUILD_TYPE=Release -DXBOXRECOMP_BUILD_D3D8=OFF); [ "$RUNNER_OS" = Windows ] && x=(-A x64); [ "$RUNNER_OS" = macOS ] && x+=("-DOPENSSL_ROOT_DIR=$(brew --prefix openssl@3)")
m() { if [ "$RUNNER_OS" = Windows ]; then cygpath -m "$1"; else echo "$1"; fi; }
for a in "old $1" "new $2"; do set -- $a
  git worktree add -q --detach "../t-$1" "$2" || exit 1
  cmake -S "$(m "$here/rest")" -B "../b-$1" "${x[@]}" "-DSRC=$(m "$(cd "../t-$1" && pwd)")" > "../$1.log" 2>&1 && cmake --build "../b-$1" --config Release -j 4 >> "../$1.log" 2>&1 || { tail -40 "../$1.log"; exit 1; }
  grep -E "nv2a_gpu_rest(.h|/test_main.c).*warning" "../$1.log" | sort -u
done
exe() { find "$top/../b-$1" -type f \( -name "$2" -o -name "$2.exe" \) | head -1; }
xbe=$(m "$top/tools/conformance/test.xbe"); n=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo "$NUMBER_OF_PROCESSORS"); echo "$n cores"
lim() { local s=$1; shift; "$@" 2>/dev/null & local p=$!; ( sleep "$s"; kill -9 $p ) > /dev/null 2>&1 & local w=$!; wait $p 2>/dev/null; kill $w 2>/dev/null; wait $w 2>/dev/null; }
t=$(exe new nv2a_gpu_rest_test); rc=0
for i in 1 2; do for k in steps threads runtime; do "$t" $k "$xbe" 2>&1 | tr -d '\r' | grep -E "FAIL|closed the pages [0-9]|used|: ok|undecod"; [ "${PIPESTATUS[0]}" = 0 ] || rc=1; done; done
both() { # both SECONDS: every version, the switch off and on
  for c in "new 0" "old 1" "new 1"; do set -- $1 $c; echo "== $2 version, RECOMP_GPU_REST=$3"; export RECOMP_GPU_REST=$3
    lim $1 "$(exe $2 gr)" "$xbe" | grep -E "idle|kick"; lim $1 "$(exe $2 fw)" "$xbe" 1 | grep apart; RECOMP_PB_SCAN=1 lim $1 "$(exe $2 wk)" "$xbe" | grep segment; done; unset RECOMP_GPU_REST; }
echo; echo "######## quiet"; both 40; echo; echo "######## again"; both 40
echo; echo "######## every core busy"; p=(); for i in $(seq "$n"); do (while :; do :; done) & p+=($!); done; both 25
kill "${p[@]}"; p=()
if [ "$RUNNER_OS" = Linux ]; then echo; echo "######## one core for all"
  for c in "new 0" "old 1" "new 1" "new 1"; do set -- $c; echo "== $1 version, RECOMP_GPU_REST=$2"; export RECOMP_GPU_REST=$2
    lim 14 taskset -c 0 "$(exe $1 fw)" "$xbe" 1 | grep apart; done; unset RECOMP_GPU_REST; fi
echo; echo "######## every core busy again"; for i in $(seq "$n"); do (while :; do :; done) & p+=($!); done
for i in 1 2; do lim 90 "$t" threads | tr -d '\r' | grep -E "FAIL|closed the pages [0-9]|: ok"; done
kill "${p[@]}"; exit $rc
