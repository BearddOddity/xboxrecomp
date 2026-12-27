#!/bin/bash
# flake.sh RUNS SHA=NAME=SWITCH... : every C test RUNS times over, three at a time, and which of them fail how often.
here=$(cd "$(dirname "$0")" && { pwd -W 2> /dev/null || pwd; }); W=..; os=${RUNNER_OS:-Linux}; N=$1; shift
P() { (cd "$1" && { pwd -W 2> /dev/null || pwd; }); }
skip="cmake_d3d8_consumer|d3d8_smoke|new_game_template|input_xinput_imports"
if [ "$os" = Windows ]; then x=(-A x64); k=(); skip="$skip|input_keyboard_sdl|.*_posix|input_sdl_hotplug|kernel_fd_limit"
else x=(-DCMAKE_BUILD_TYPE=Release -DXBOXRECOMP_BUILD_D3D8=OFF); k=(-- -k); fi
for a in "$@"; do IFS='=' read -r sha name sw <<< "$a"
  git worktree add -q --detach "$W/f-$name" "$sha" || exit 1
  cmake -S "$here/super" -B "$W/g-$name" "${x[@]}" "-DSRC=$(P "$W/f-$name")" "-DSKIP=$skip" "-DONLY=" > "$W/$name.log" 2>&1 || { tail -30 "$W/$name.log"; exit 1; }
  cmake --build "$W/g-$name" --config Release -j 4 "${k[@]}" >> "$W/$name.log" 2>&1
done
for round in 1 2; do for a in "$@"; do IFS='=' read -r sha name sw <<< "$a"; t0=$SECONDS
  for on in 0 $sw; do export RECOMP_GPU_REST=$on
    for i in $(seq "$N"); do ctest --test-dir "$W/g-$name" -C Release -j 3 --timeout 90 --output-on-failure > "$W/$name-$on-$round-$i.txt" 2>&1; done
    echo "== $name, RECOMP_GPU_REST=$on, $N runs: $(cat "$W/$name-$on-$round-"*.txt | tr -d '\r' | grep -aE '\*\*\*(Failed|Exception|Timeout)' | sed -E 's/.*Test +#[0-9]+: ([^ ]+).*\*\*\*([A-Za-z]+).*/\1:\2/' | sort | uniq -c | sort -rn | awk '{printf "%s x%s  ", $2, $1}')"
  done; echo "   ($((SECONDS - t0)) s)"; done; done
echo; echo "how they failed:"; for t in vblank_ack_test pgraph_trap_spin_off; do cat "$W"/*-[01]-[12]-*.txt | tr -d '\r' | grep -aE -A45 "Test +#[0-9]+: $t .*\*\*\*(Failed|Exception)" | grep -aE "FAIL|failed|\*\*\*|rror" | sort | uniq -c | sort -rn | head -12; done
