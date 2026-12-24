#!/bin/bash
# repeat.sh ROUNDS SHA=NAME[=SWITCH]...: every test that has to do with time, ROUNDS times for each change, in turns, with its
# switch on. Prints which tests fail now and then, how often, and what they said the first time.
here=$(cd "$(dirname "$0")" && pwd); N=$1; shift; skip="cmake_d3d8_consumer|d3d8_smoke|new_game_template|input_xinput_imports"
x=(-DCMAKE_BUILD_TYPE=Release -DXBOXRECOMP_BUILD_D3D8=OFF); [ "$RUNNER_OS" = macOS ] && x+=("-DOPENSSL_ROOT_DIR=$(brew --prefix openssl@3)")
for a in "$@"; do IFS='=' read -r sha n sw <<< "$a"
  git worktree add -q --detach "../t-$n" "$sha" || exit 1
  cmake -S "$here/super" -B "../b-$n" "${x[@]}" "-DSRC=$(cd "../t-$n" && pwd)" "-DSKIP=$skip" -DONLY= > "../$n.cfg.log" 2>&1 || { tail -20 "../$n.cfg.log"; exit 1; }
  cmake --build "../b-$n" -j 4 -- -k > "../$n.build.log" 2>&1
done
for i in $(seq "$N"); do for a in "$@"; do IFS='=' read -r sha n sw <<< "$a"
  [ -n "$sw" ] && export "$sw=1"
  ctest --test-dir "../b-$n" -j 3 --timeout 90 --output-on-failure -R "irq_|vblank_ack|waitable_timer|gpu_rest|kernel_wait|apu_|kernel_events|win32_" > "../$n.$i.log" 2>&1
  [ -n "$sw" ] && unset "$sw"
  sed -n '/The following tests FAILED/,$p' "../$n.$i.log" | sed -nE 's/^[[:space:]]*[0-9]+ - ([^ ]+) .*/\1/p' >> "../$n.failed"
done; done
for a in "$@"; do IFS='=' read -r sha n sw <<< "$a"; echo "== $n ${sw:+with $sw=1}, $N rounds"; sort "../$n.failed" | uniq -c
  sort -u "../$n.failed" | while read -r f; do c=$(grep -cx "$f" "../$n.failed"); [ "$c" = "$N" ] && continue
    echo "-- $f failed $c of $N times. The first one:"; for i in $(seq "$N"); do l=../$n.$i.log; grep -q "Test *#[0-9]*: $f \.*\*\*\*" "$l" && { grep -A45 "Test *#[0-9]*: $f \.*\*\*\*" "$l"; break; }; done
  done
done
exit 0
