#!/bin/bash
# ml.sh N SHA=NAME... : how often memory_layout_posix_test fails, each version with the switch off and on, and how.
here=$(cd "$(dirname "$0")" && pwd); cd "$here/.."; xbe=$PWD/tools/conformance/test.xbe; N=$1; shift
one() { RECOMP_GPU_REST=$3 timeout 20 "$1" "$2" > "$5.$4.txt" 2>&1; r=$?; if [ $r = 0 ]; then rm -f "$5.$4.txt"; else echo "rc $r"; fi; }
export -f one
for a in "$@"; do sha=${a%%=*}; name=${a#*=}
  git worktree add -q --detach "../p-$name" "$sha" || exit 1
  cmake -S ci/ml -B "../q-$name" -DCMAKE_BUILD_TYPE=Release -DXBOXRECOMP_BUILD_D3D8=OFF "-DSRC=$(cd "../p-$name" && pwd)" > "../$name.log" 2>&1 && cmake --build "../q-$name" -j 4 >> "../$name.log" 2>&1 || { tail -30 "../$name.log"; exit 1; }
done
for i in 1 2; do for a in "$@"; do name=${a#*=}; for on in 0 1; do [ "$name$on" = main1 ] && continue; t0=$SECONDS
  echo "== $name, RECOMP_GPU_REST=$on: $(seq "$N" | xargs -P 4 -I{} bash -c "one ../q-$name/ml $xbe $on {} ../out-$name-$on-$i" | sort | uniq -c | tr '\n' ',') of $N failed ($((SECONDS-t0)) s)"
done; done; done
echo "what failed:"; cat ../out-* 2>/dev/null | grep -aE "FAIL|failed|WARNING" | sed -E 's/0x[0-9a-f]+/N/g' | sort | uniq -c | sort -rn | head -20
