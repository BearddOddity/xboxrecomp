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
| 5 | Package: `dist\<game>\` with the exe, `recomp.env`, `host.env`, `play.bat` and `rebuild\` |
| 6 | Look run: the packaged exe started as a player would, a frame every 10 s. Proves it starts and reads its own `recomp.env` |
| 7 | Pad ladder (`--goal play`): other generic pads when Start/A got no answer |
| 8 | Launcher: compiled for this game with Rust's `cargo` (skipped without it) |
| 9 | Export: `recomp.env`, `config\seed_functions.json`, `slow_chunks.txt`, `config\test_pad.txt`, `auto_recomp\best_frame.png`, `report.md`, `summary.json` committed on `auto-recomp/<date>` |

The export uses a git worktree: the repo's own checkout and any unsaved work
in it are left alone. It never commits to `main`. `--push` pushes the branch.
A folder that isn't a git repo gets the files copied in, old ones kept as
`.bak-<date>`.

A stopped run (Ctrl+C, a crash, a reboot) picks up after the last finished
rung when started again. `--restart` runs them all again.

## The package

`<project>\dist\<game>\`, also zipped:

| File | What |
|---|---|
| `<game>.exe` (+ `.pdb`, `.dll`) | The recompiled game |
| `<Game> Launcher.exe` | Play, settings and rebuild, made for this one game (below) |
| `recomp.env` | The switches the probe locked |
| `host.env` | This PC's own settings: controller (`RECOMP_HID=auto`), audio buffers. Wins over `recomp.env` |
| `play.bat` | Starts the game without the launcher; asks once for the game folder |
| `rebuild\auto_recomp.py` | This tool |
| `rebuild\recipe\` | The project without the lifted code: CMake project, hand-written sources, `recomp.env`, seeds, `slow_chunks.txt`, test pad, report |
| `rebuild\game.json` | What the launcher was compiled with |

No game files, ever: the package is checked for XBEs, ISOs, movies and sound
banks before it is zipped, and deleted if one is there. The player brings
their own copy.

## The launcher

A small Rust program (`launcher\`), compiled once per game after the switches
are locked: the game's name, exe, XBE hash, the SDK commit and the locked
`recomp.env` are baked in (`build.rs` reads `AR_GAME_JSON`). Tabs:

- **Play**: pick your game folder (its `default.xbe` is checked against the
  baked hash), then Play. Output goes to `play.log`.
- **Settings**: controller, fullscreen, window size, movie skip, audio
  buffers. Saved to `host.env`. Can put back the locked `recomp.env`.
- **Rebuild**: *Rebuild from my XBE* lifts and builds the game again from the
  player's own `default.xbe` with the locked switches (`--rebuild`, no
  probe). *Find the switches again* runs the whole probe. Both fetch the SDK
  at the baked commit when it is not there. *Use the new build* copies the
  new exe in (the old one kept as `.exe.bak`).

Needs Rust (`cargo`) where the package is made, not where it is played. To
build it by hand: `cargo build --release --manifest-path launcher\Cargo.toml`
(without `AR_GAME_JSON` it shows a demo game).

## Rebuild from an XBE

```
py -3 rebuild\auto_recomp.py --rebuild --project <copy of rebuild\recipe> --game-dir <your game> --sdk <SDK> [--sdk-url URL --sdk-ref COMMIT]
```

Lifts and builds with the recipe's `recomp.env` as it is, packages, and runs
the look run. Passes when it gets as far as the recipe's own run did (up to
running). A different XBE (another region or version) gets a warning: the
seeds and switches may not fit it.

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
| `--max-hours N` | Time limit per game: a rung still running then is stopped |
| `--no-spin` | `first_boot` only |
| `--no-package` / `--no-zip` / `--no-launcher` | Leave out the package, its zip, or the launcher |
| `--look-secs N` | Length of the look run (150) |
| `--rebuild` | Lift and build an existing project with its switches as they are |
| `--sdk-url URL` / `--sdk-ref COMMIT` | Clone the SDK into `--sdk` when it is not there |
| `--restart` | Run every rung again instead of resuming |
| `--fresh` | Delete the project first (only one this tool made) |
| `--no-wait` | Don't wait for other builds, probes or games on this PC |
| `--pad none` | No test pad |
| `--run-env KEY=VALUE` | Pass a host-side switch to every run, never locked (e.g. `RECOMP_HID=auto`); also goes into `host.env` |
| `--sdk DIR` | SDK checkout (default: the one this file is in) |
| `--all` | Test aid: every game in a folder, one after another, and a table |

`RECOMP_*` variables set in your shell are not passed to the game: they would
skew every probe run. Use `--run-env`.

## Not found by the probe

Host-side switches (controller profile, audio buffer sizes) and anything the
probe has no candidate for. See the report's last section.

## Tests

```
python3 -m pytest -q test-tools/auto_recomp
cargo test --release --manifest-path test-tools/auto_recomp/launcher/Cargo.toml
```

A fake SDK (the real `tools/first_boot.py`, every tool it calls faked, a fake
game and a fake `cargo`) walks every verdict, the ladder, re-lifts, the
package, the launcher build, a rebuild and the export.
