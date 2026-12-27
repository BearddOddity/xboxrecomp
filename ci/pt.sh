#!/bin/bash
# pt.sh SHA=NAME... : how often pgraph_trap_spin_off fails, each version with the switch off and on.
here=$(cd "$(dirname "$0")" && pwd); cd "$here/.."; xbe=$PWD/tools/conformance/test.xbe
one() { RECOMP_GPU_REST=$3 timeout 20 "$1" spin-off "$2" > "$5.$4.txt" 2>&1; r=$?; if [ $r = 0 ]; then rm -f "$5.$4.txt"; else echo "rc $r"; fi; }
export -f one
for a in "$@"; do sha=${a%%=*}; name=${a#*=}
  git worktree add -q --detach "../p-$name" "$sha" || exit 1
  cmake -S ci/pt -B "../q-$name" -DCMAKE_BUILD_TYPE=Release -DXBOXRECOMP_BUILD_D3D8=OFF "-DSRC=$(cd "../p-$name" && pwd)" > "../$name.log" 2>&1 && cmake --build "../q-$name" -j 4 >> "../$name.log" 2>&1 || { tail -30 "../$name.log"; exit 1; }
done
for i in 1 2; do for a in "$@"; do name=${a#*=}; for on in 0 1; do t0=$SECONDS
  echo "== $name, RECOMP_GPU_REST=$on: $(seq 4000 | xargs -P 6 -I{} bash -c "one ../q-$name/pt $xbe $on {} ../out-$name-$on-$i" | sort | uniq -c | tr '\n' ',') of 4000 failed ($((SECONDS-t0)) s)"
done; done; done
for f in $(ls ../out-* 2> /dev/null | head -4); do echo "--- $f"; tail -12 "$f"; done
