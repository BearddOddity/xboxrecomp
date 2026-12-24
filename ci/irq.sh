#!/bin/bash
# irq.sh ROUNDS SHA=NAME...: irq_progress_test over and over, three at a time, and which lines fail
here=$(cd "$(dirname "$0")" && pwd); N=$1; shift; cd ..
x=(-DCMAKE_BUILD_TYPE=Release -DXBOXRECOMP_BUILD_D3D8=OFF); [ "$RUNNER_OS" = macOS ] && x+=("-DOPENSSL_ROOT_DIR=$(brew --prefix openssl@3)")
for a in "$@"; do n=${a#*=}; git -C "$here/.." worktree add -q --detach "$PWD/i-$n" "${a%%=*}" || exit 1
  cmake -S "$here/super" -B "ib-$n" "${x[@]}" "-DSRC=$PWD/i-$n" "-DSKIP=cmake_d3d8_consumer|d3d8_smoke|new_game_template|input_xinput_imports" -DONLY=irq_progress > "i-$n.log" 2>&1 && cmake --build "ib-$n" -j 4 >> "i-$n.log" 2>&1 || { tail -20 "i-$n.log"; exit 1; }
done
for i in $(seq "$N"); do for a in "$@"; do n=${a#*=}; c=(); for k in 1 2 3; do ctest --test-dir "ib-$n" -V > "i-$n.$i.$k.txt" 2>&1 & c+=($!); done; wait "${c[@]}"; done; done
for a in "$@"; do n=${a#*=}; echo "== $n: $(cat i-$n.*.txt | grep -c '100% tests passed') of $((N*3)) passed"; cat i-$n.*.txt | grep FAIL | sed 's/^[0-9]*: *//' | sort | uniq -c; done
