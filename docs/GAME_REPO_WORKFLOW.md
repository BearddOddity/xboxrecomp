# Game Repo Workflow (read this first)

> [!IMPORTANT]
> **Your game goes in its OWN repo. Never commit game work to xboxrecomp.**
> xboxrecomp stays game-agnostic. Your overrides, game-only patches and notes live in your game repo.
> The generated C and the game's files sit in that folder too, but git leaves them out (see its `.gitignore`).
> SDK fixes go to *your fork* of xboxrecomp, then back upstream as an opt-in pull request.

## Pick a way to start

| I want to... | Use | Where the SDK lives |
|---|---|---|
| Get a game going, nothing else | [A. GitHub template](#a-github-template) | `start.py` gets it. Not in your repo, no submodule. (`--submodule URL` makes it route B) |
| Fix the SDK too, and send fixes back | [B. Contributor](#b-contributor-your-fork-as-a-submodule) | Your fork, as the `xboxrecomp/` submodule |
| Do each step myself, on this PC or on GitHub | [C. By hand](#c-by-hand-local-or-github) | A clone beside your project |

All three can start from the [template repo](https://github.com/BearddOddity/xboxrecomp-game-template), and all three give you the same project files. A and B go on with one command, on Windows, Linux and macOS; C can too, or never use it:

```bash
py -3 start.py --game-dir "D:/games/My Game"       # Windows
python3 start.py --game-dir ~/games/my-game        # Linux, macOS
```

It finds the SDK, checks your PC, fills in what is still a placeholder from your `default.xbe`, then lifts, builds and finds the switches the game needs (`tools.first_boot`). Run it as often as you like: it never overwrites a file you edited.

What each system needs first. `start.py` checks it, names what is missing and gives the command below, so you can also just run it:

| System | Once per PC |
|---|---|
| Windows | [Python](https://www.python.org/downloads/), [Git](https://git-scm.com/), [CMake](https://cmake.org/download/) and Visual Studio 2022 with **Desktop development with C++** |
| Linux | Python 3.10+ and Git from your package manager, then `bash tools/linux/install_deps.sh` in the SDK folder (Debian, Ubuntu, Arch, Fedora) |
| macOS | [Homebrew](https://brew.sh), then `brew install python cmake sdl2 libepoxy pkg-config openssl@3` |

The one Python package the tools need is not on the list: `start.py` keeps it in `.venv` inside the SDK folder. Pictures come from Direct3D 11 on Windows and OpenGL on Linux and macOS, where fewer games have been tried. Use an Apple Silicon Mac if you can: on an Intel one the runtime does not emulate the sound chip or the USB pads, so a game that waits for either stops there.

The commands below say `py -3`, the Windows launcher. On Linux and macOS type `python3`.

You can [change from A or C to B](#start-contributing-later) later with one command.

## A. GitHub template

1. Open [xboxrecomp-game-template](https://github.com/BearddOddity/xboxrecomp-game-template) and click **Use this template**. Private is fine.
2. Clone your new repo, and open a terminal in it.
3. Run it, then save what it made:

   ```bash
   py -3 start.py --game-dir "D:/games/My Game"
   git add -A
   git commit -m "First boot"
   git push
   ```

The template repo holds three files (`README.md`, `.gitignore`, `start.py`). `start.py` adds the rest from the SDK it gets, so a new game always starts from the current `templates/new-game`.

- **The SDK** is a plain clone in `xboxrecomp/`, which your repo ignores. `game.toml` (`[toolkit]`) records its commit, so a clone of your repo on another PC gets the same SDK.
- **Newer SDK:** `py -3 start.py --update`, then commit `game.toml`.

## B. Contributor: your fork as a submodule

```
  sp00nznet/xboxrecomp  <-- pull request (opt-in, generic fixes only)
          ^
          |  fork
  YOU/xboxrecomp  (your fork)
          ^
          |  git submodule at xboxrecomp/
  YOU/my-game-recomp  (your game repo: template + your own code)
```

**From the template repo**, steps 2 to 4 are one command: fork xboxrecomp, make your repo as in route A, and add your fork to the first run. Then save what it made:

```bash
py -3 start.py --submodule https://github.com/YOU/xboxrecomp.git --game-dir "D:/games/My Game"
git add -A
git commit -m "First boot"
git push
```

Without the template repo:

1. **Fork** xboxrecomp on GitHub (Fork button, top right).
2. **Create an empty repo** on GitHub for your game, e.g. `my-game-recomp`. Private is fine.
3. **Make the game project, linked to your fork.** Clone your fork once, then run the tool from it:

   ```bash
   git clone https://github.com/YOU/xboxrecomp.git
   cd xboxrecomp
   py -3 -m tools.new_game ../my-game-recomp --fork https://github.com/YOU/xboxrecomp.git
   ```

   This copies `templates/new-game/`, runs `git init`, and adds your fork as the `xboxrecomp/` submodule. The template's CMake builds against it automatically.

   Add `--xbe path/to/default.xbe` to also fill `src/main.c` (entry point, title name, paths) from the XBE. Add `--toml` for an [xboxrecomp-cli](https://github.com/apexJCL/xboxrecomp-cli) `game.toml` with the title ID and sha256 filled in.
4. **Push the game repo:**

   ```bash
   cd ../my-game-recomp
   git remote add origin https://github.com/YOU/my-game-recomp.git
   git add -A
   git commit -m "init"
   git push -u origin HEAD
   ```

   `game/`, `game_files/`, `*.xbe`, `*.iso` and the generated C (`src/recomp/gen/`) are in the template's `.gitignore`. Keep the game's files in one of those two folders and they stay on your PC.

5. **Fixed something in the SDK?** Do it inside `xboxrecomp/` (the submodule), on a branch:

   ```bash
   cd xboxrecomp
   git checkout -b fix/my-kernel-import
   # edit, test, commit
   git push -u origin fix/my-kernel-import      # goes to YOUR fork
   ```

   Open a pull request from that branch to `sp00nznet/xboxrecomp`, following [CONTRIBUTING.md](../CONTRIBUTING.md). Then commit the new submodule pointer in your game repo, so the game builds against your fix today.

6. **Cloning your game repo on another PC?** Use `git clone --recursive`, or run `git submodule update --init` after a plain clone. Without it `xboxrecomp/` is empty and the build falls back to `../xboxrecomp`.
7. **Getting newer SDK changes:** click "Sync fork" on your fork's GitHub page, then in the game repo run `py -3 start.py --update`. It keeps the branch and the commits you are on, and prints the command that saves the new pointer.

`start.py` works here too: it uses the submodule, and gets it first if you cloned without `--recursive`.

## C. By hand: local or GitHub

1. **Clone the SDK**, and put your project beside it:

   ```bash
   git clone https://github.com/BearddOddity/xboxrecomp.git
   ```

2. **Copy the template.** For a local project:

   ```bash
   cp -r xboxrecomp/templates/new-game my-game-recomp    # Windows cmd: xcopy /E /I xboxrecomp\templates\new-game my-game-recomp
   cd my-game-recomp
   git init
   ```

   For a GitHub project, make an **empty** repo on GitHub first (no README), then copy into its clone:

   ```bash
   git clone https://github.com/YOU/my-game-recomp.git
   cp -r xboxrecomp/templates/new-game/. my-game-recomp/    # Windows cmd: xcopy /E xboxrecomp\templates\new-game my-game-recomp
   cd my-game-recomp
   ```

3. **Fill it in.** `start.py` does this from your `default.xbe`. By hand it is four things:

   | File | Fill in |
   |---|---|
   | `CMakeLists.txt` | `project(your_game_recomp C)`: the name your program gets |
   | `src/main.c` | The entry point, XBE path and game folder. `py -3 -m tools.xbe_parser <default.xbe>`, run in `xboxrecomp/`, prints the entry point |
   | `recomp.env` | The game's switches. Make the file with `py -3 -m tools.env_table ../my-game-recomp/recomp.env`, run in `xboxrecomp/` |
   | `README.md` | The title |

4. **Go on** by hand: the project's README lists every command under **By hand**, and [Getting Started, Step 1](GETTING_STARTED.md#step-1-extract-the-xbe) explains each one. `start.py` is not needed, so you can delete it; or let it take over from here.
5. **Save it**, the last line only for a GitHub project:

   ```bash
   git add -A
   git commit -m "init"
   git push -u origin HEAD
   ```

The build looks for the SDK in `xboxrecomp/` inside your project, then in `../xboxrecomp`. For any other place pass `-DXBOXRECOMP_DIR=<path>` to CMake, once for each new `build/`.

## Start contributing later

Started with A, and fixed something in the SDK? Fork xboxrecomp on GitHub, then run `start.py` again with `--submodule https://github.com/YOU/xboxrecomp.git`. To only link the fork, without lifting and building:

```bash
cd xboxrecomp
py -3 -m tools.new_game .. --fork https://github.com/YOU/xboxrecomp.git
```

The clone becomes the submodule, with the commits you made in it, and you are on route B from step 5. From C, run the same command from your SDK clone with your project's folder in place of `..`; your fork is added as a fresh submodule.

## What goes where

Rule of thumb: **if the change names a game, it stays in the game repo. If it helps every game, PR it.**
