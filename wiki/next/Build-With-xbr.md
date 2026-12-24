# Build With xbr

> **Level:** Beginner · **Time:** 30 to 60 minutes, mostly downloads

**`xbr` is a separate tool that does all the recompiling steps for you. It doesn't need Visual Studio, and it can make a version of your port for other people to install.** It is made by [@apexJCL](https://github.com/apexJCL) and has its own project, [xboxrecomp-cli](https://github.com/apexJCL/xboxrecomp-cli).

You don't need it. The other pages of this Wiki use only xboxrecomp itself. What they teach about crashes, switches and fixes also helps when you use xbr.

## Is it for you?

| | The steps in this Wiki | xbr |
|---|---|---|
| **What you get** | A program for the system you're on | A program for Windows, made on Windows, Linux or macOS |
| **Compiler** | Visual Studio | Downloads its own, so you don't need Visual Studio |
| **Finding the switches** | `start.py` tries them for you | You try them yourself |
| **Good for** | Getting your first game going | Building without Visual Studio, for a Steam Deck, or for other people |

## Step 1: Install uv

You need Git and Python, which [[Set Up Your PC]] installs, and **uv**, a small program that downloads and runs Python tools. On Windows:

<!-- skip: installs a program -->
```powershell
winget install -e --id astral-sh.uv
```

Then close the terminal and open a new one. On Linux and macOS, follow [uv's own instructions](https://docs.astral.sh/uv/getting-started/installation/).

Do you have uv already? Update it first: `winget upgrade --id astral-sh.uv`. Versions before 0.13 stop with a message about `--no-build`.

## Step 2: Make your project

Change the path to your own disc image, and keep the quotes:

<!-- skip: xbr is not part of xboxrecomp -->
<!-- swap: D:\Discs\My Game.iso => C:\testgame\crashes.iso -->
```powershell
cd C:\recomp
uvx --from git+https://github.com/apexJCL/xboxrecomp-cli xbr new mygame --xbe "D:\Discs\My Game.iso"
cd mygame
```

It makes a folder called `mygame`, and tells you what it found: the game's title, its ID, and where its code starts. It also looks for [the graphics wait](Fix-a-Problem#the-graphics-wait), and answers it for you if it can.

## Step 3: Recompile and build

On Linux and macOS, type `./mygame` instead of `.\mygame`.

<!-- skip: xbr is not part of xboxrecomp -->
<!-- swap: D:\Discs\My Game.iso => C:\testgame\crashes.iso -->
```powershell
.\mygame import "D:\Discs\My Game.iso"
.\mygame setup
.\mygame all
```

- `import` copies the game's files into your project.
- `setup` downloads the tools it needs, into this folder only.
- `all` recompiles the game and builds it. A large game takes a while.

At the end you have `build-win\mygame_recomp.exe`.

## Step 4: Get it further

The first run crashes here too. xbr's [porting guide](https://github.com/apexJCL/xboxrecomp-cli/blob/main/docs/porting.md) explains how to run your game on each system, and what to do after a crash.

## Which xboxrecomp does it use?

By default, xbr uses apexJCL's own version of xboxrecomp. It has a few things that the main version doesn't, such as building a real macOS program.

Would you rather use the main version, the one this Wiki is about? Add this to the end of the `xbr new` command:

<!-- skip: not something it prints -->
```text
--toolkit-url https://github.com/sp00nznet/xboxrecomp.git --toolkit-branch main
```

## Handy commands

| Command | What it does |
|---|---|
| `.\mygame doctor` | Says what is missing on your PC, and what to do about it |
| `.\mygame analyze`, then `.\mygame recomp` | Recompiles again, for example after you added a function |
| `.\mygame build` | Builds again after you changed something |
| `.\mygame --help` | Lists everything else |

xbr keeps the facts about your game in one file, `game.toml`: its name, its ID, and which versions of the tools to use. You can edit it. The [guide to game.toml](https://github.com/apexJCL/xboxrecomp-cli/blob/main/docs/manifest.md) explains each line.

## If something goes wrong

| You see | What to do |
|---|---|
| `no uv 0.5.31+ on PATH` | Install uv (step 1), then open a new terminal |
| `can't be installed because it is marked as --no-build` | Update uv: `winget upgrade --id astral-sh.uv` |
| `gen/ is stale` | Run `analyze`, then `recomp`, and build again |
| `title ID 0x... is not ...` | This disc image is a different game than the one you started with |
| `llvm-mingw ... quarantined` (macOS) | Run `xattr -dr com.apple.quarantine third_party/llvm-mingw-*` in your project folder |

xbr's [own list](https://github.com/apexJCL/xboxrecomp-cli/blob/main/docs/troubleshooting.md) has more. Questions about xbr go to [its project](https://github.com/apexJCL/xboxrecomp-cli/issues).

**Next:** [[Words Explained]]
