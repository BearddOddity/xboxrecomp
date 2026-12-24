#!/bin/bash
# rest.sh SHA: how long the sleeping GPU thread takes to wake here, and its own test, quiet and busy.
here=$(cd "$(dirname "$0")" && pwd); git worktree add -q --detach ../t-rest "$1" || exit 1
cd ..; SRC=$PWD/t-rest; [ "$RUNNER_OS" = Windows ] && { SRC=$(cygpath -m "$SRC"); here=$(cygpath -m "$here"); }
x=(-DCMAKE_BUILD_TYPE=Release -DXBOXRECOMP_BUILD_D3D8=OFF); [ "$RUNNER_OS" = Windows ] && x=(-A x64); [ "$RUNNER_OS" = macOS ] && x+=("-DOPENSSL_ROOT_DIR=$(brew --prefix openssl@3)")
cmake -S "$here/rest" -B b-rest "${x[@]}" "-DSRC=$SRC" > rest.log 2>&1 && cmake --build b-rest --config Release -j 4 >> rest.log 2>&1 || { tail -40 rest.log; exit 1; }
gr=$(find b-rest -type f \( -name gr -o -name gr.exe \) | head -1); t=$(find b-rest -type f \( -name nv2a_gpu_rest_test -o -name nv2a_gpu_rest_test.exe \) | head -1); xbe=$SRC/tools/conformance/test.xbe
for m in steps runtime; do $t $m "$xbe" 2>/dev/null | tail -1; done
for sw in 0 1; do echo "== RECOMP_GPU_REST=$sw, quiet"; RECOMP_GPU_REST=$sw $gr "$xbe" 2>/dev/null | grep -E "idle|kick"; done
run() { for i in 1 2 3 4 5 6; do s=$(date +%s); $t threads 2>/dev/null | grep -E "closed|FAIL|threads:" | tr -d '\r' | tr '\n' ' '; echo "$(($(date +%s)-s)) s"; done; }
echo "== threads test, quiet"; run
echo "== threads test beside 3 busy programs"; for i in 1 2 3; do (while :; do :; done) & p+=($!); done; run
for sw in 0 1; do echo "== RECOMP_GPU_REST=$sw beside 3 busy programs"; RECOMP_GPU_REST=$sw $gr "$xbe" 2>/dev/null | grep -E "idle|kick"; done; kill "${p[@]}"
exit 0
