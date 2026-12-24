# Fix a Problem

> **Level:** Everyone · **Use:** look up what you see

**Find what you see on the left, and do what it says on the right.** The sections follow the order of the work, from installing the tools to a game that has been running for an hour.

| When did it go wrong? | Go to |
|---|---|
| While you were installing tools or typing a command | [Commands and tools](#commands-and-tools) |
| `recompile.cmd` stopped in steps 1 to 6 | [Turning the game into C](#turning-the-game-into-c) |
| `recompile.cmd` stopped in step 7 | [Building the .exe](#building-the-exe) |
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
| `not an XDVDFS image` | The file isn't a complete Xbox disc image. Copy the game from your disc again |
| A command with `\` in it fails in Git Bash | Use Windows PowerShell or Command Prompt. In Git Bash, `\` means something else |
| `seed_from_log` says `No seedable addresses in the log`, but you can see `Failed to resolve VA` in it | Windows PowerShell saved the log in a format that the tools can't read. Start the game with `play.cmd`, which saves it the right way |

## Turning the game into C

| You see | What to do |
|---|---|
| `File not found: ...default.xbe` | The game's files aren't in the `game` folder. Do [Step 2](Recompile-Your-Game#step-2-put-the-games-files-in-it) again |
| `Invalid XBE magic` | That file isn't an Xbox program, or the copy is damaged. Copy it from your disc again |
| `Analysis JSON not found` | Step 1 of the script didn't finish. Run `recompile.cmd` from the start |
| It finds fewer missing functions than the log shows | That's fine. It leaves out addresses that aren't really code, because adding those breaks the build |

## Building the .exe

| You see | What to do |
|---|---|
| `'cmake' is not recognized` | Close the terminal and open a new one. Still there? Install [CMake](https://cmake.org/download/) by hand, and choose **Add CMake to the system PATH** |
| `Running 'nmake' '-?' failed` | Visual Studio isn't installed. Do [Step 2 of the set-up](Set-Up-Your-PC#step-2-install-the-tools) again |
| `No CMAKE_C_COMPILER could be found` | Visual Studio is there, but its C++ part isn't. Open **Visual Studio Installer**, choose **Modify**, and tick **Desktop development with C++** |
| `add_subdirectory given source ... which is not an existing directory` | The project can't find xboxrecomp. The two folders must be next to each other: `C:\recomp\xboxrecomp` and `C:\recomp\my-game` |
| `CMakeCache.txt directory ... is different` | You moved or renamed the project folder. Delete the `build` folder in it, and run `recompile.cmd` again |
| `cannot open file ... .exe` (LNK1104 or LNK1168) | The game is still running. Close it, or end it in Task Manager (Ctrl+Shift+Esc) |
| `Cannot open include file: 'recomp_types.h'` | The translation didn't finish, so there's nothing to build yet. Run `recompile.cmd` and look at step 6 |
| `sub_00123456 already defined` | You wrote this function yourself, and the old generated one is still there. Run `recompile.cmd`, which leaves the generated one out |
| `unresolved external symbol sub_00123456` | You removed a function from `recomp_manual.c`. Run `recompile.cmd`, which puts the generated one back |
| `'dr2': undeclared identifier` or `'cr0': undeclared identifier` | The tools took some data for code. Put an empty version of that function in `recomp_manual.c`, as in [Step 5 of the crash page](Find-Out-Why-It-Crashes#step-5-write-the-fix) |
| One file, `recomp_` and a number, takes hours or fills up your memory | The compiler struggles with one huge function. See [below](#one-file-that-takes-forever) |
| `out of heap space`, or your PC runs out of memory | In `recompile.cmd`, change `/MP4` to `/MP1`. It builds one file at a time, which is slower but needs less memory |

### One file that takes forever

Add this line at the end of `CMakeLists.txt` in your project folder, with the name of the slow file in it:

```cmake
set_source_files_properties(src/recomp/gen/recomp_0042.c PROPERTIES COMPILE_OPTIONS "/Od")
```

`/Od` tells the compiler to build that one file as it is, without trying to make it faster.

## Starting the game

| You see | What to do |
|---|---|
| `Failed to load default.xbe` | The program looks for the `game` folder in the place you start it from. Start it with `play.cmd`, which always starts in the right place |
| `Failed to resolve VA`, or `start routine ... not found in dispatch` | The tools missed a function. Run `recompile.cmd`, then `play.cmd` |
| It ends right away, and the log looks fine | The game's main thread is probably one of the functions that the tools missed. Run `recompile.cmd` once more, and look at step 2: did it add something? |
| `[CRASH]` | [[Find Out Why It Crashes]] |
| The game says there's a problem with the disc | Add `set RECOMP_ASYNC_IO=1` to `play.cmd` |
| `[FILE] missing` | The game wants a file that isn't in your `game` folder. Copy all the files from the disc again |
| `no bridge for ordinal` and a number | The game asked for something from the Xbox's system software that xboxrecomp doesn't have yet. Post the line on [Discord](https://discord.gg/CRpzGWZFcu) |
| A function in `recomp_manual.c` is ignored | It must have exactly the same name as the generated one, `sub_` and the address. Then run `recompile.cmd` |
| Your own function's answer never arrives | Did you write `extern uint32_t g_eax;` yourself? Take that line out, and use the `#include` from [Step 5 of the crash page](Find-Out-Why-It-Crashes#step-5-write-the-fix) |

## Black or frozen window

Most of these are switches: you add the line to `play.cmd`. [[Get to the Title Screen]] shows how, and explains what the game is doing at each stage.

| You see | What to do |
|---|---|
| No window at all | Add `set RECOMP_FB_WINDOW=1` |
| A black window from the start | Add `set RECOMP_PB_EXEC=1` and `set RECOMP_AC97_READY=1` |
| Still black, and the game keeps running | [The graphics wait](#the-graphics-wait) |
| Black or frozen during an intro movie | Move that one movie out of the `game` folder for now. The last `.xmv`, `.bik`, `.sfd` or `.wmv` file in the log is the one |
| A title screen that stays black | Add `set RECOMP_HEAP_RECLAIM=1` |
| A loading screen that never ends | Add these four together: `set RECOMP_PB_WALK=dma`, `set RECOMP_TITLE_KEVENTS=1`, `set RECOMP_PGRAPH_TRAP=1`, `set RECOMP_VBLANK=1` |
| It still never ends, or it stops right after reading a file | Add the line `xbox_SetDeferredIoApc(1);` to `src\main.c`, below `g_xbox_mem_offset = xbox_GetMemoryOffset();` |
| It waits a long time, as if it's looking for a network | Add `set RECOMP_ETH_LINK=0` |
| It crashes in the part called `DSOUND`, right after the picture starts working | Add `set RECOMP_AC97_READY=1` |
| "Press Start", but nothing happens | Plug in the controller: [Stage 5](Get-to-the-Title-Screen#stage-5-the-menu-answers-you) |

### The graphics wait

On an Xbox, the game sends work to the graphics chip and then waits until the chip has caught up. On your PC there is no such chip, so many games wait forever. One line in `main.c` answers them.

**1. Find the line for your game.** This small script looks for the wait in the game's code. Make the file:

```powershell
cd C:\recomp\my-game
notepad find_wait.py
```

Paste this in and save:

<!-- file: ../my-game/find_wait.py -->
```python
# Finds the graphics wait in the game's code, and prints the line for main.c.
import re

game = open("game/default.xbe", "rb").read()
wait = re.compile(rb"\x8b\x35(....)(?:\x57\x8b\xf8)?\x8b\x46(.)\x8b\x08\x8b\x46(.)\x8b\xd0\x2b\xd1", re.S)
lines = {"xbox_Nv2aMirrorFence(0x%08X, 0x%02X, 0x%02X);"
         % (int.from_bytes(m[1], "little"), m[3][0], m[2][0]) for m in wait.finditer(game)}
print("\n".join(sorted(lines)) or "Not found. This game waits in another way.")
```

Then run it:

```powershell
py -3 find_wait.py
```

It answers with a line like this one:

<!-- swap: 0x00235528 => 0x00013000 -->
```text
xbox_Nv2aMirrorFence(0x00235528, 0x2C, 0x30);
```

**2. Add that line to `src\main.c`**, below `g_xbox_mem_offset = xbox_GetMemoryOffset();`:

<!-- insert: ../my-game/src/main.c, below "g_xbox_mem_offset = xbox_GetMemoryOffset();" -->
```c
    xbox_Nv2aMirrorFence(0x00235528, 0x2C, 0x30);
```

**3. Run `recompile.cmd`, then `play.cmd`.** The log now has a line that starts with `NV2A fence mirror`.

<!-- run: ../my-game/recompile.cmd -->
<!-- run: ../my-game/play.cmd -->
<!-- see: Game returned. Cleaning up... -->

This tells the game that the graphics chip is always done. That gets you past the wait, but now and then something may be drawn wrong. The [exact way](https://github.com/sp00nznet/xboxrecomp/blob/v0.19.0/docs/technical/d3d8ltcg-device-context.md#when-something-does-read-the-pushbuffer) takes more work, and can wait until the game runs.

**Did it say "Not found"?** Then the game uses another version of Microsoft's graphics library, or its own. [Ask on Discord](Ask-for-Help), and say which game it is.

## After a while

| You see | What to do |
|---|---|
| It crashes after half an hour or more | Look for `Failed to resolve VA` lines in the log. Each one can leave a little on the game's stack, until it's full. Fix those first |
| It stops at a different place each time | Add `set RECOMP_DISPATCH_GATE=1` to `play.cmd` |
| File names or texts turn into garbage | The game wrote over its own texts. See [the memory guide](https://github.com/sp00nznet/xboxrecomp/blob/v0.19.0/docs/technical/memory-layout.md#rdata-string-corruption) |
| The game runs too fast | Add both `set RECOMP_VBLANK=1` and `set RECOMP_FLIP_PACING=1` to `play.cmd` |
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
