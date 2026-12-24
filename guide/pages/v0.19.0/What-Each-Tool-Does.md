# What Each Tool Does

> **Level:** Beginner · **Use:** look up a tool

**Six tools do the main work, and `recompile.cmd` runs them for you.** The rest help when something goes wrong, or when you want to know more about your game.

Run every tool from the xboxrecomp folder:

```powershell
cd C:\recomp\xboxrecomp
```

Add `--help` to see what a tool can do, for example `py -3 -m tools.disasm --help`.

## The main tools, in order

| | Tool | What it does |
|---|---|---|
| 1 | `tools.xbe_parser` | Reads the `.xbe`, and lists its title, its parts, and what it needs from the Xbox |
| 2 | `tools.seed_from_log` | Reads the log of your last run, and notes down functions that were missing |
| 3 | `tools.disasm` | Finds where every function starts and ends |
| 4 | `tools.func_id` | Recognises code from well-known libraries |
| 5 | `tools.abi_analysis` | Works out how functions pass values to each other |
| 6 | `tools.recomp` | Writes everything out as C |

After that, CMake and Visual Studio build the `.exe`.

## When something goes wrong

| Tool | What it does |
|---|---|
| `tools/doctor.py` | Reads all the results and your log, and lists what looks suspicious. Useful when you [[Ask for Help]] |
| `tools/stackwalk.py` | Turns the `GS` lines of a `[WATCHDOG]` report into a list of functions |
| `tools/symbolize.py` | Finds the function that belongs to an address in your `.exe` |
| `tools.kernel_audit.coverage` | Lists which parts of the Xbox's system software your game needs, and which ones xboxrecomp has |
| `tools.diff` | Runs one function in two ways and shows the first difference. For people who fix the translator |

## Looking inside your game

| Tool | What it does |
|---|---|
| `tools.xiso` | Lists or unpacks the files on a disc image |
| `tools.xmv` | Shows what is in an Xbox movie file (`.xmv`), and converts it |
| `tools.rtti` | Finds the names of the game's classes, if the game still has them |
| `tools.debug_symbols` | Finds the names of the original source files, if the game still has them |
| [`ghidra_naming`](https://github.com/sp00nznet/xboxrecomp/blob/v0.19.0/tools/ghidra_naming/README.md), [`ida_naming`](https://github.com/sp00nznet/xboxrecomp/blob/v0.19.0/tools/ida_naming/README.md) | Bring over real function names from Ghidra or IDA, two programs for studying code |
| `tools.split` | Writes one file of Xbox code per function, for people who want to rewrite a game by hand ([guide](https://github.com/sp00nznet/xboxrecomp/blob/v0.19.0/docs/DECOMP.md)) |

## Checking the toolkit itself

You only need these when you change xboxrecomp and want to [share your fix](Share-Your-Fixes).

| Command | What it does |
|---|---|
| `py -3 -m pytest tools/` | Runs the tests of all the tools. No game needed |
| `py -3 -m tools.conformance` | Runs small pieces of Xbox code on your real processor and as translated C, and compares the two ([guide](https://github.com/sp00nznet/xboxrecomp/blob/v0.19.0/docs/technical/conformance-testing.md)) |

## More detail

The [guide to the tools](https://github.com/sp00nznet/xboxrecomp/blob/v0.19.0/tools/README.md) has every option, and shows what each tool writes.

<!-- Left out, because only people who work on xboxrecomp itself need them:
tools.capture, tools.resolve, tools.sdk_validate, tools.validate_ordinals.
Left out, because it only prepares a project for xbr: tools.new_game. -->

**Next:** [[Build With xbr]]
