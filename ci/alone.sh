#!/bin/bash
# alone.sh SHA=NAME[=SWITCH]... : each change by itself on upstream main. One source folder and one
# build folder, so only what a change touches is built again. Prints what fails there and not on main.
here=$(cd "$(dirname "$0")" && { pwd -W 2> /dev/null || pwd; }); W=${W:-..}; os=${RUNNER_OS:-Linux}; J=${J:-4}
P() { (cd "$1" && { pwd -W 2> /dev/null || pwd; }); }
MAIN=e71693bb389e604cefd2f39dc35cc18b1a8ff5c2
skip="cmake_d3d8_consumer|d3d8_smoke|new_game_template|input_xinput_imports"
if [ "$os" = Windows ]; then x=(-A x64); k=(); skip="$skip|input_keyboard_sdl|.*_posix|input_sdl_hotplug|kernel_fd_limit"
else x=(-DCMAKE_BUILD_TYPE=Release -DXBOXRECOMP_BUILD_D3D8=OFF); k=(-- -k); fi
[ "$os" = macOS ] && x+=("-DOPENSSL_ROOT_DIR=$(brew --prefix openssl@3)")
[ -d "$W/t" ] || git worktree add -q --detach "$W/t" $MAIN || exit 1
run() { # run LABEL: every test, then the failed ones again up to 5 times; the rest in LABEL.bad
  ctest --test-dir "$W/b" -C Release -j 3 --timeout 90 --output-on-failure > "$W/$1.log" 2>&1
  n=$(sed -n 's/.* tests passed, \([0-9]*\) tests* failed out of \([0-9]*\)/\2 tests, \1 failed at first/p' "$W/$1.log" | tr -d '\r')
  ctest --test-dir "$W/b" -C Release --rerun-failed --repeat until-pass:5 --timeout 90 --output-on-failure > "$W/$1.again.log" 2>&1
  sed -n 's/^[[:space:]]*[0-9]* - \([^ ]*\) .*/\1/p' <(sed -n '/tests passed/,$p' "$W/$1.again.log") | tr -d '\r' | sort -u > "$W/$1.bad"
  grep -q "tests failed out of 0\|No tests were found" "$W/$1.log" && echo "$1: NO TESTS"
  echo "$1: ${n:-all pass}, still failing after 5 tries: $(tr '\n' ' ' < "$W/$1.bad") (failed at first: $(grep -aE '\*\*\*' "$W/$1.log" | sed -E 's/.*Test +#[0-9]+: ([^ ]+).*\*\*\*([A-Za-z]+).*/\1:\2/' | sort -u | tr '\n' ' '))"
}
bad=0
for a in $MAIN=main "$@"; do
  IFS='=' read -r sha name sw <<< "$a"; t0=$SECONDS
  git -C "$W/t" checkout -q --detach $sha || { echo "$name: no such commit"; bad=1; continue; }
  cmake -S "$here/super" -B "$W/b" "${x[@]}" "-DSRC=$(P "$W/t")" "-DSKIP=$skip" "-DONLY=" > "$W/$name.cfg.log" 2>&1 || { echo "$name: does not configure"; tail -30 "$W/$name.cfg.log"; bad=1; continue; }
  cmake --build "$W/b" --config Release -j $J "${k[@]}" > "$W/$name.build.log" 2>&1 || grep -E "error|Undefined|undefined|ld: " "$W/$name.build.log" | sort -u | head -8 | cut -c1-200
  for on in "" $sw; do
    l=$name${on:+-on}; [ -n "$on" ] && export $on=1
    run $l
    [ $name = main ] || comm -13 "$W/main.bad" "$W/$l.bad" | while read -r f; do echo "NEW FAILURE in $l: $f"; grep -A25 -F "$f" "$W/$l.again.log" | tail -30; done
    [ $name = main ] || [ -z "$(comm -13 "$W/main.bad" "$W/$l.bad")" ] || bad=1
    [ -n "$on" ] && unset $on
  done
  echo "   ($name took $((SECONDS - t0)) s)"
done
exit $bad
