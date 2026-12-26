# YOUR_GAME_NAME

<!-- template -->
> **Starting a new game?** This is the xboxrecomp game template.
>
> 1. Click **Use this template** (top right) and make your repo. Private is fine.
> 2. Clone your new repo and open a terminal in it.
> 3. Pick a route:
>
> | Route | Where the SDK lives | Do this |
> |---|---|---|
> | **1. No submodule** | A clone your repo ignores; `game.toml` records its commit | Run the command under [Build it](#build-it) |
> | **2. SDK as a submodule** | In your repo, at `xboxrecomp/`, from your own fork | [Fork the SDK](https://github.com/BearddOddity/xboxrecomp/fork), then add `--submodule https://github.com/YOU/xboxrecomp.git` to that command, the first time only |
> | **3. By hand** | A clone beside your repo | Skip `start.py` and follow [By hand](#by-hand) |
>
> Routes 1 and 2 add the rest of the project and fill it in from your
> `default.xbe`, this README's title included. You can go from route 1 to 2
> later: run the command again with `--submodule`.
<!-- /template -->

A static recompilation of an original Xbox game, made with
[xboxrecomp](https://github.com/sp00nznet/xboxrecomp). You need your own copy
of the game: no game files are in this repo, and none may be added to it.

## Build it

```bash
py -3 start.py --game-dir "D:/games/My Game"       # Windows
python3 start.py --game-dir ~/games/my-game        # Linux, macOS
```

`--game-dir` is the folder your game was extracted to, the one with
`default.xbe` in it.

`start.py` gets the SDK, checks this PC has the build tools and says how to fix
what is missing, then lifts, builds and probes the game. The first run can take
an hour. Run it again after a pull; it never overwrites a file you edited.

<!-- template -->
## By hand

Every step yourself, without `start.py`. You need Python 3.10+, Git, CMake and
a C compiler. On Linux and macOS type `python3` for `py -3`.

1. Get the SDK beside this repo, and the project files into it (skip the copy
   when `src/` is here already). In this repo's folder:

   ```bash
   git clone https://github.com/BearddOddity/xboxrecomp.git ../xboxrecomp
   cp -r ../xboxrecomp/templates/new-game/. .      # Windows cmd: xcopy /E /Y ..\xboxrecomp\templates\new-game .
   ```

   `start.py` is yours to delete.
2. From here on, work in the SDK's folder. `GAME` is your `default.xbe`, and
   `../my-game` is this repo:

   ```bash
   cd ../xboxrecomp
   py -3 -m tools.setup_check --xbe GAME
   py -3 -m tools.env_table ../my-game/recomp.env
   py -3 -m tools.xbe_parser GAME --json my_analysis.json
   ```

   `setup_check` names what is missing, with the command that fixes it (the
   Python package `capstone`, on a new PC). Fix that before you go on.
3. Fill in the project: the name in `CMakeLists.txt` (`project(...)`), and in
   `src/main.c` the entry point the last command printed, `YOUR_GAME_XBE_PATH`
   and `YOUR_GAME_DIR`.
4. Lift the game to C, one tool after the other:

   ```bash
   py -3 -m tools.disasm GAME --analysis-json my_analysis.json
   py -3 -m tools.func_id GAME
   py -3 -m tools.abi_analysis GAME
   py -3 -m tools.recomp GAME --all --split 250 --split-functions 1000 --exclude-manual ../my-game/src/recomp_manual.c --gen-dir ../my-game/src/recomp/gen
   ```

   `--exclude-manual` leaves out the functions you write in `recomp_manual.c`
   yourself. Lift and build again after each change to which ones those are.
5. Build it, back in this repo's folder:

   ```bash
   cd ../my-game
   cmake -S . -B build
   cmake --build build --config Release
   ```

   The program is in `build\Release\` with Visual Studio, else in `build/`.
   Start it from this folder: `YOUR_GAME_DIR` counts from where you are.

What each step does, and what to do when the game crashes:
[Getting Started](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/GETTING_STARTED.md).
<!-- /template -->

## What is where

| Path | What |
|---|---|
| `src/main.c` | Starts the game: entry point, paths |
| `src/recomp_manual.c` | Functions replaced by hand |
| `recomp.env` | The `RECOMP_*` switches this game needs |
| `config/seed_functions.json` | Functions the lifter missed, found by running the game |
| `game.toml` | The SDK commit this game builds with (`[toolkit]`), when `start.py` got the SDK |
| `xboxrecomp/` | The SDK: a clone git ignores, or a submodule. By hand it is `../xboxrecomp` |
| `src/recomp/gen/`, `first_boot/`, `game/` | Generated code, logs, your game files. Never committed |

## The SDK

The SDK is [xboxrecomp by sp00nznet](https://github.com/sp00nznet/xboxrecomp).
For now this project gets it from
[BearddOddity's fork](https://github.com/BearddOddity/xboxrecomp), because the
tools `start.py` runs are not in the original yet. A submodule needs them too:
use that fork, or your own fork of it.

- **Get a newer one:** `py -3 start.py --update` (`python3` on Linux and macOS)
- **Fixed something in it?** Link your fork with `start.py --submodule URL`, then
  open a pull request from it: see [Game Repo Workflow](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/GAME_REPO_WORKFLOW.md).

If a change names this game, it belongs here. If it helps every game, it
belongs in the SDK.
