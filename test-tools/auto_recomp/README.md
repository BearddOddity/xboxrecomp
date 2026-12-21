# auto_recomp (test tool)

**Test tool only. Not part of the SDK, not for upstream.**

One command, no AI: point it at a game folder and it makes a fresh project,
finds the opt-in `RECOMP_*` switches the game needs, locks them into
`recomp.env`, and commits the result to the game repo on a new branch.

It only runs the SDK's own tools: `setup_check`, `new_game`, `first_boot`
(lift, build, `env_probe --lock`, `seed_from_log`) and `env_probe`.

## Run it

Windows: double-click `auto_recomp.bat` and answer the two questions, or:

```
py -3 test-tools\auto_recomp\auto_recomp.py --game-dir "D:\games\My Game"
py -3 test-tools\auto_recomp\auto_recomp.py --game-dir "D:\games\My Game" --repo "D:\repos\my-game-recomp"
py -3 test-tools\auto_recomp\auto_recomp.py --game-dir "D:\games" --random
```

`--game-dir` can be one game, or a folder of games (it lists them, or picks
one with `--random`). One game per run.

## What it does

| Step | What |
|---|---|
| 0 | `tools.setup_check`: stops if the PC is missing something |
| 1 | `tools.new_game`: fresh project in `<sdk>\..\auto_recomp_work\<game>`; a second run reuses it |
| 2 | Test pad: Start, then A, every 4 s from 45 s (`RECOMP_PAD_SCRIPT`) |
| 3 | `tools.first_boot`: lift, build, probe, lock, seed, repeat |
| 4 | Spin: if the goal isn't reached, `env_probe` again with longer runs (45 s / 300 s, then 90 s / 420 s), more passes and branches. New seeds or a newly locked `RECOMP_GUEST_LOCK` re-lift first |
| 5 | Export: `recomp.env`, `config\seed_functions.json`, `slow_chunks.txt`, `auto_recomp\best_frame.png`, `report.md`, `summary.json` committed on `auto-recomp/<date>` |

The export uses a git worktree: the repo's own checkout and any unsaved work
in it are left alone. It never commits to `main`. `--push` pushes the branch.
A folder that isn't a git repo gets the files copied in, old ones kept as
`.bak-<date>`.

## Verdicts

| Verdict | Means |
|---|---|
| responds | Running, and the test pad's presses made the game load new files (menu, garage, level) |
| running | Last run lived to the end, frames still coming, picture lit. Title, attract loop or menu |
| froze | Drew, then frames stopped |
| black | Lived, but the picture is black |
| exited | The game quit or rebooted early |
| crash | Crashed |
| no-run / no-build | The probe never ran / no exe came out |

`--goal title` (default) stops at running. `--goal play` keeps climbing until
responds. Only a look at `best_frame.png` says if it is the title screen, and
only playing says playable.

## Options worth knowing

| Option | What |
|---|---|
| `--repo DIR` | Game repo to commit to (default: the project) |
| `--push` | Push the export branch |
| `--goal play` | Climb until the pad's presses load something |
| `--max-hours N` | Start no ladder rung after N hours |
| `--no-spin` | `first_boot` only |
| `--fresh` | Delete the project first (only one this tool made) |
| `--pad none` | No test pad |
| `--run-env KEY=VALUE` | Pass a host-side switch to every run, never locked (e.g. `RECOMP_HID=auto`) |
| `--sdk DIR` | SDK checkout (default: the one this file is in) |

`RECOMP_*` variables set in your shell are not passed to the game: they would
skew every probe run. Use `--run-env`.

## Not found by the probe

Host-side switches (controller profile, audio buffer sizes) and anything the
probe has no candidate for. See the report's last section.

## Tests

```
python3 -m pytest -q test-tools/auto_recomp
```

A fake SDK (the real `tools/first_boot.py`, every tool it calls faked) walks
every verdict, the ladder, re-lifts and the export.
