# Fix a Problem

> **Level:** Everyone · **Use:** look up what you see

**Find what you see on the left, and do what it says on the right.** The sections follow the order of the work, from installing the tools to a game that has been running for an hour.

| When did it go wrong? | Go to |
|---|---|
| While you were installing tools or typing a command | [Commands and tools](#commands-and-tools) |
| `start.py` says `[FAIL]`, or it stops before `round 1` | [Commands and tools](#commands-and-tools) |
| `start.py` says `a step failed` | [When a step fails](#when-a-step-fails) |
| The game stops soon after it starts | [Starting the game](#starting-the-game) |
| The window is black, or the picture is frozen | [Black or frozen window](#black-or-frozen-window) |
| It ran for a while first | [After a while](#after-a-while) |
| It says something scary, but the game runs | [Messages you can ignore](#messages-you-can-ignore) |

Is there an address after `Xbox VA of fault`? Look it up on [[Look Up a Crash Address]].

## Commands and tools

| You see | What to do |
|---|---|
| `'py' is not recognized` | Close the terminal and open a new one. If that doesn't help, type `python` instead of `py -3` |
| `No module named 'capstone'` | Run `py -3 -m pip install capstone` |
| `No module named 'tools'` | You're in the wrong folder. Run `cd C:\recomp\xboxrecomp` first |
| `[FAIL]` and a `Fix:` line | Do what the `Fix:` line says, then run `py -3 start.py` again |
| `no default.xbe in ...` | The game's files aren't in the `game` folder. Do [Step 2](Recompile-Your-Game#step-2-put-the-games-files-in-it) again |
| `... is inside this repo, so "git add -A" would commit your game files` | Your game's files are in a folder that would end up online. Move them to the folder called `game` |
| `not an XDVDFS image` | The file isn't a complete Xbox disc image. Copy the game from your disc again |
| A command with `\` in it fails in Git Bash | Use Windows PowerShell or Command Prompt. In Git Bash, `\` means something else |
| `seed_from_log` says `No seedable addresses in the log`, but you can see `Failed to resolve VA` in it | Windows PowerShell saved the log in a format that the tools can't read. Start the game with `play.cmd`, which saves it the right way |

## When a step fails

`a step failed` comes with the name of a log, `first_boot\steps.log`. Open it, press Ctrl+End, and read the last lines. Look those up here.

**While it reads the game or writes the C code**

| You see | What to do |
|---|---|
| `Invalid XBE magic` | That file isn't an Xbox program, or the copy is damaged. Copy it from your disc again |
| It finds fewer missing functions than the log shows | That's fine. It leaves out addresses that aren't really code, because adding those breaks the build |

**While it builds your program**

| You see | What to do |
|---|---|
| `No CMAKE_C_COMPILER could be found` | Visual Studio is there, but its C++ part isn't. Open **Visual Studio Installer**, choose **Modify**, and tick **Desktop development with C++** |
| `CMakeCache.txt directory ... is different` | You moved or renamed the project folder. Delete the `build` folder in it, and start again |
| `cannot open file ... .exe` (LNK1104 or LNK1168) | The game is still running. Close it, or end it in Task Manager (Ctrl+Shift+Esc) |
| `Cannot open include file: 'recomp_types.h'` | The translation didn't finish, so there's nothing to build yet. Look further up in the log |
| `sub_00123456 already defined` | You wrote this function yourself, but the tools didn't see it. Its first line in `src\recomp_manual.c` must be `void sub_00123456(void)`. Then run `recompile.cmd` or `start.py` again |
| `unresolved external symbol sub_00123456` | You removed a function from `recomp_manual.c`. Run `recompile.cmd` or `start.py`, which puts the generated one back |
| `'dr2': undeclared identifier` or `'cr0': undeclared identifier` | The tools took some data for code. Put an empty version of that function in `recomp_manual.c`, as in [Step 5 of the crash page](Find-Out-Why-It-Crashes#step-5-write-the-fix) |
| `stalled ... -> slow_chunks.txt` | Nothing to do. One file took too long, so it's built in a simpler way from now on. If one file still takes hours, [ask on Discord](Ask-for-Help) |

## Starting the game

| You see | What to do |
|---|---|
| `Failed to load default.xbe` | The program looks for the `game` folder in the place you start it from. Start it with `play.cmd`, which always starts in the right place |
| `Failed to resolve VA`, or `start routine ... not found in dispatch` | The tools missed a function. Run `py -3 start.py` again, or `recompile.cmd` if you have one |
| It ends right away, and the log looks fine | The game's main thread is probably one of the functions that the tools missed. Run `py -3 start.py` once more. Does it say `new seed(s)`? |
| It ends right away, and the log says `HalReturnToFirmware` | The game checks whether it has a real disc. Turn on `RECOMP_DVD_STRUCTURE=1` |
| A switch in `recomp.env` does nothing | Is the `#` in front of it gone? The log lists the switches that are on, in the `[ENV]` lines at the top |
| `[CRASH]` | [[Find Out Why It Crashes]] |
| The game says there's a problem with the disc | Turn on `RECOMP_ASYNC_IO=1` |
| `[FILE] missing` | The game wants a file that isn't in your `game` folder. Copy all the files from the disc again |
| `no bridge for ordinal` and a number | The game asked for something from the Xbox's system software that xboxrecomp doesn't have yet. Post the line on [Discord](https://discord.gg/CRpzGWZFcu) |
| A function in `recomp_manual.c` is ignored | It must have exactly the same name as the generated one, `sub_` and the address. Then run `recompile.cmd` |
| Your own function's answer never arrives | Did you write `extern uint32_t g_eax;` yourself? Take that line out, and put `#include "recomp/gen/recomp_types.h"` at the top of the file |

## Black or frozen window

Most of these are switches. You turn them on in `recomp.env`: take away the `#` in front, and save. [[Get to the Title Screen]] explains what the game is doing at each stage.

| You see | What to do |
|---|---|
| No window at all | Turn on `RECOMP_FB_WINDOW=1` |
| A black window from the start | Turn on `RECOMP_PB_EXEC=1` and `RECOMP_AC97_READY=1` |
| Still black, and the game keeps running | [The graphics wait](#the-graphics-wait) |
| Black or frozen during an intro movie | Turn on `RECOMP_SKIP_MOVIES=1` for now |
| A title screen that stays black | Turn on `RECOMP_HEAP_RECLAIM=1` |
| A loading screen that never ends | Turn these five on together: `RECOMP_PB_WALK=dma`, `RECOMP_TITLE_KEVENTS=1`, `RECOMP_PGRAPH_TRAP=1`, `RECOMP_VBLANK=1`, `RECOMP_IO_APC_DEFER=1` |
| It stops right after reading a file | Turn on `RECOMP_IO_APC_DEFER=1` |
| It waits a long time, as if it's looking for a network | Turn on `RECOMP_ETH_LINK=0` |
| It crashes in the part called `DSOUND`, right after the picture starts working | Turn on `RECOMP_AC97_READY=1` |
| "Press Start", but nothing happens | Turn on `RECOMP_USB=1` and `RECOMP_KEYBOARD=1` |

### The graphics wait

On an Xbox, the game sends work to the graphics chip and then waits until the chip has caught up. On your PC there is no such chip, so many games wait forever. `start.py` finds the address that this is about and tries it for you. Did it not help, or did you change something since? Then do it yourself:

**1. Find the address in your game:**

```powershell
cd C:\recomp\xboxrecomp
py -3 -m tools.d3d_wait ..\my-game\game\default.xbe
```

The last line it prints is the switch, with the address in it:

<!-- swap: 0x00235528 => 0x00013000 -->
```text
RECOMP_D3D_DEVICE=0x00235528
```

**2. Put that line in `recomp.env`**, at the end:

<!-- append: ../my-game/recomp.env -->
```text
RECOMP_D3D_DEVICE=0x00235528
```

**3. Double-click `play.cmd`.** The log now has a line that starts with `NV2A fence mirror`.

<!-- run: ../my-game/play.cmd -->
<!-- see: Game returned. Cleaning up... -->

Did it print a line with two more numbers at the end, like `0x00235528:0x30:0x34`? Copy the whole line. Some games need it that way.

**Did it say `No XDK D3D GPU wait found`?** Then the game uses its own graphics code. [Ask on Discord](Ask-for-Help), and say which game it is.

## After a while

| You see | What to do |
|---|---|
| It crashes after half an hour or more | Look for `Failed to resolve VA` lines in the log. Each one can leave a little on the game's stack, until it's full. Fix those first |
| It stops at a different place each time | Turn on `RECOMP_DISPATCH_GATE=1` |
| File names or texts turn into garbage | The game wrote over its own texts. See [the memory guide](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/memory-layout.md#rdata-string-corruption) |
| The game runs too fast | Turn on both `RECOMP_VBLANK=paced` and `RECOMP_FLIP_PACING=1` |
| Something is wrong that worked before | Undo your last change, and play again. This is why it helps to [save versions](Put-Your-Port-on-GitHub) |

## Messages you can ignore

| You see | Why it's fine |
|---|---|
| Many `FAILED` lines for files | Games look for extra files that were never on the disc. One game did this about 290 times and still reached its title screen |
| `contentmeta.xbx` not found | You have no saved games yet |
| `Unresolved kernel ordinal`, in a file called `xbox_kernel.log` | That is an older list which the game doesn't use |
| `NtFsControlFile(0x90020) - stub` | The game cleans up an old part of the Xbox's hard disk. Yours doesn't have one |
| Yellow warnings while building | Translated code looks odd to a compiler. Only `error` stops a build |

## Not in the list?

[[Ask for Help]] shows where to ask, and what to put in your question so that someone can answer it.
