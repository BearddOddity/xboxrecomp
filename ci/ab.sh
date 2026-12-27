#!/bin/bash
# ab.sh ROUNDS SHA=NAME... : versions in turn on one machine, with every core busy and with one core for all.
here=$(cd "$(dirname "$0")" && pwd); cd "$here/.."; top=$PWD; R=$1; shift
x=(-DCMAKE_BUILD_TYPE=Release -DXBOXRECOMP_BUILD_D3D8=OFF); [ "$RUNNER_OS" = Windows ] && x=(-A x64)
m() { if [ "$RUNNER_OS" = Windows ]; then cygpath -m "$1"; else echo "$1"; fi; }
for a in "$@"; do sha=${a%%=*}; n=${a#*=}
  git worktree add -q --detach "../t-$n" "$sha" || exit 1
  cmake -S "$(m "$here/rest")" -B "../b-$n" "${x[@]}" "-DSRC=$(m "$(cd "../t-$n" && pwd)")" > "../$n.log" 2>&1 && cmake --build "../b-$n" --config Release -j 4 --target fw >> "../$n.log" 2>&1 || { tail -40 "../$n.log"; exit 1; }
done
exe() { find "$top/../b-$1" -type f \( -name fw -o -name fw.exe \) | head -1; }
lim() { local s=$1; shift; "$@" 2>/dev/null & local p=$!; ( sleep "$s"; kill -9 $p ) > /dev/null 2>&1 & local w=$!; wait $p 2>/dev/null; kill $w 2>/dev/null; wait $w 2>/dev/null; }
xbe=$(m "$top/tools/conformance/test.xbe"); c=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo "$NUMBER_OF_PROCESSORS"); echo "$c cores"
one() { # one EXE XBE: everything on the first core
  if [ "$RUNNER_OS" = Linux ]; then lim 14 taskset -c 0 "$1" "$2" 1 -1 435 130
  else powershell -NoProfile -Command "\$p = Start-Process -PassThru -NoNewWindow -RedirectStandardOutput one.txt -RedirectStandardError one.err -FilePath '$(cygpath -w "$1")' -ArgumentList '$2','1','-1','435','130'; \$p.ProcessorAffinity = 1; if (-not \$p.WaitForExit(14000)) { \$p.Kill() }"; cat one.txt; fi; }
export RECOMP_GPU_REST=1
echo "######## every core busy"; p=(); for i in $(seq "$c"); do (while :; do :; done) & p+=($!); done
for i in $(seq "$R"); do for a in "$@"; do n=${a#*=}; lim 14 "$(exe "$n")" "$xbe" 1 -1 435 130 | grep apart | sed "s/^/$n $i: /"; done; done
kill "${p[@]}"
echo "######## one core for all"; for a in "$@"; do n=${a#*=}; one "$(exe "$n")" "$xbe" | grep apart | sed "s/^/$n: /"; done
