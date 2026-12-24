# What Each Tool Does

> **Level:** Beginner · **Use:** look up a tool

**You start one command, `start.py`, and it runs the others for you.** This page says what each of them does, for when something goes wrong or when you want to know more about your game.

`start.py` lives in your game's folder. Run all the others from the xboxrecomp folder:

```powershell
cd C:\recomp\xboxrecomp
```

Add `--help` to see what a tool can do, for example `py -3 -m tools.disasm --help`.

## The ones that do everything for you

| Tool | What it does |
|---|---|
| `start.py` | Checks your PC, fills in your project, and starts the next one |
| `tools.first_boot` | Recompiles, builds and tries your game, and starts again when it finds missing functions |
| `tools.env_probe` | Runs your game many times, and finds out which switches help |
| `tools.build_watch` | Builds your program, and steps in when one file takes too long |

## What happens in each round

| | Tool | What it does |
|---|---|---|
| 1 | `tools.disasm` | Finds where every function starts and ends |
| 2 | `tools.func_id` | Recognises code from well-known libraries |
| 3 | `tools.abi_analysis` | Works out how functions pass values to each other |
| 4 | `tools.recomp` | Writes everything out as C |
| 5 | `tools.build_watch` | Builds the program |
| 6 | `tools.env_probe` | Tries the switches |
| 7 | `tools.seed_from_log` | Reads the logs, and notes down functions that were missing |

## When something goes wrong

| Tool | What it does |
|---|---|
| `tools.setup_check` | Checks your PC, and says how to fix what is missing |
| `tools/doctor.py` | Reads all the results and your log, and lists what looks suspicious. Useful when you [[Ask for Help]] |
| `tools.d3d_wait` | Finds the address that a game waits for when [the graphics wait](Fix-a-Problem#the-graphics-wait) holds it up |
| `tools/stackwalk.py` | Turns the `GS` lines of a `[WATCHDOG]` report into a list of functions |
| `tools/symbolize.py` | Finds the function that belongs to an address in your `.exe` |
| `tools.kernel_audit.coverage` | Lists which parts of the Xbox's system software your game needs, and which ones xboxrecomp has |
| `tools.diff` | Runs one function in two ways and shows the first difference. For people who fix the translator |

## Looking inside your game

| Tool | What it does |
|---|---|
| `tools.xbe_parser` | Reads the `.xbe`, and lists its title, its parts, and what it needs from the Xbox |
| `tools.xiso` | Lists or unpacks the files on a disc image |
| `tools.xmv` | Shows what is in an Xbox movie file (`.xmv`), and converts it |
| `tools.rtti` | Finds the names of the game's classes, if the game still has them |
| `tools.debug_symbols` | Finds the names of the original source files, if the game still has them |
| [`ghidra_naming`](https://github.com/BearddOddity/xboxrecomp/blob/contribution/tools/ghidra_naming/README.md), [`ida_naming`](https://github.com/BearddOddity/xboxrecomp/blob/contribution/tools/ida_naming/README.md) | Bring over real function names from Ghidra or IDA, two programs for studying code |
| `tools.split` | Writes one file of Xbox code per function, for people who want to rewrite a game by hand ([guide](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/DECOMP.md)) |

## Starting a project

| Tool | What it does |
|---|---|
| `tools.new_game` | Makes a new project folder, and can [link it to your own copy of xboxrecomp](Share-Your-Fixes#keep-working-on-xboxrecomp-and-your-game-together) |
| `tools.env_table` | Writes a fresh `recomp.env`, with every switch turned off except the window |

## Checking the toolkit itself

You only need these when you change xboxrecomp and want to [share your fix](Share-Your-Fixes).

| Command | What it does |
|---|---|
| `py -3 -m pytest tools/` | Runs the tests of all the tools. No game needed |
| `py -3 -m tools.conformance` | Runs small pieces of Xbox code on your real processor and as translated C, and compares the two ([guide](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/conformance-testing.md)) |

## More detail

The [guide to the tools](https://github.com/BearddOddity/xboxrecomp/blob/contribution/tools/README.md) has every option, and shows what each tool writes.

<!-- Left out, because only people who work on xboxrecomp itself need them:
tools.capture, tools.resolve, tools.sdk_validate, tools.validate_ordinals. -->

**Next:** [[Build With xbr]]
