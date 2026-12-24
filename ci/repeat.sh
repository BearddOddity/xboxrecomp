#!/bin/bash
# repeat.sh ROUNDS SHA=NAME...: every test ROUNDS times for each change, in turns. Prints which tests
# fail now and then, how often, and what they said the first time.
here=$(cd "$(dirname "$0")" && pwd); N=$1; shift; skip="cmake_d3d8_consumer|d3d8_smoke|new_game_template|input_xinput_imports"
for a in "$@"; do n=${a#*=}
  git worktree add -q --detach "../t-$n" "${a%%=*}" || exit 1
  cmake -S "$here/super" -B "../b-$n" -DCMAKE_BUILD_TYPE=Release -DXBOXRECOMP_BUILD_D3D8=OFF "-DSRC=$(cd "../t-$n" && pwd)" "-DSKIP=$skip" -DONLY= > "../$n.cfg.log" 2>&1 || { tail -20 "../$n.cfg.log"; exit 1; }
  cmake --build "../b-$n" -j 4 -- -k > "../$n.build.log" 2>&1
done
for i in $(seq "$N"); do for a in "$@"; do n=${a#*=}
  ctest --test-dir "../b-$n" -j 3 --timeout 90 --output-on-failure > "../$n.$i.log" 2>&1
  sed -n '/tests failed out of/,$p' "../$n.$i.log" | sed -n 's/^[[:space:]]*[0-9]* - \([^ ]*\) (\(Failed\|Timeout\|SEGFAULT\|Subprocess.*\|SIG.*\|Not Run\)).*/\1/p' >> "../$n.failed"
done; done
for a in "$@"; do n=${a#*=}; echo "== $n, $N rounds"; sort "../$n.failed" | uniq -c
  sort -u "../$n.failed" | while read -r f; do c=$(grep -cx "$f" "../$n.failed"); [ "$c" = "$N" ] && continue
    echo "-- $f failed $c of $N times. The first one:"; for l in $(ls -tr ../$n.[0-9]*.log); do grep -q " - $f (" "$l" && { grep -A40 -E "Test +#[0-9]+: $f \.+\*\*\*" "$l" | head -45; break; }; done
  done
done
exit 0
