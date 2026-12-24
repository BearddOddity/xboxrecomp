# Practice Without a Game

> **Level:** Beginner · **Time:** 15 min

**You take a tiny `.xbe` file through every step, until it runs as a program on your PC.** If this works, your PC is ready for a real game, and you know what each step does.

The file comes with xboxrecomp. It isn't a game. It holds five small functions, and one of them adds three numbers. By the end of this page, that Xbox code gives you an answer on your own PC.

With a real game, one command does all of these steps for you. Here you do them one by one, so you know what happens inside.

You need [[Set Up Your PC]] first. Open a terminal and go to the xboxrecomp folder:

```powershell
cd C:\recomp\xboxrecomp
```

## Step 1: Make a project

Every game gets its own project folder, next to the xboxrecomp folder. You start from a copy of the starter project, then put the game's file in a folder called `game`:

```powershell
xcopy /E /I templates\new-game ..\practice-game
mkdir ..\practice-game\game
copy tools\conformance\test.xbe ..\practice-game\game\default.xbe
```

`default.xbe` is the name every Xbox game uses for its main program. An `.xbe` is to an Xbox what an `.exe` is to Windows.

## Step 2: Read the file

```powershell
py -3 -m tools.xbe_parser ..\practice-game\game\default.xbe --json ..\practice-game\game\default_analysis.json
```

This reads the file's own description of itself: its title, its parts, and which Xbox system functions it uses. Among the lines it prints:

```text
  XBE Analysis Report
  Title ID: 0x12345678
--- Sections (1) ---
--- Kernel Imports (0) ---
JSON exported to: ..\practice-game\game\default_analysis.json
```

A real game has many more sections, and usually 100 to 150 kernel imports. The *kernel* is the Xbox's own system software.

## Step 3: Find the functions

```powershell
py -3 -m tools.disasm ..\practice-game\game\default.xbe -v
```

A program is made of functions, small pieces of code that each do one job. This step works out where each one starts and ends. Near the end you should see:

```text
  Functions by section:
    .text                       5
```

Five functions. A real game has tens of thousands.

## Step 4: Label what you find

```powershell
py -3 -m tools.func_id ..\practice-game\game\default.xbe -v
py -3 -m tools.abi_analysis ..\practice-game\game\default.xbe -v
```

The first command recognises common code, such as Microsoft's standard libraries. The second works out how functions pass values to each other. You should see:

```text
  Unknown:            5  (100.0%)
abi_analysis: analyzed 5 functions, skipped 0 (no readable bytes)
```

"Unknown" is right here: the practice file has no library code in it.

## Step 5: Translate it to C

```powershell
py -3 -m tools.recomp ..\practice-game\game\default.xbe --all --split 250 --split-functions 1000 --gen-dir ..\practice-game\src\recomp\gen
```

This is the step that everything else is for. You should see:

```text
Translating 5 functions...
5/5 functions (0 failed), 144 lines of C, 1 source files
```

Have a look at what it made:

```powershell
notepad ..\practice-game\src\recomp\gen\recomp_0000.c
```

The first function is the one that adds three numbers. Shortened, it looks like this:

```c
void sub_00011000(void)
{
    eax = MEM32(ebp + 8);            /* take the first number */
    eax = eax + MEM32(ebp + 0xC);    /* add the second */
    eax = eax + MEM32(ebp + 0x10);   /* add the third */
}
```

`sub_00011000` means "the function at Xbox address 00011000". `eax` and `ebp` are the Xbox processor's own small storage slots, called registers. `MEM32(...)` reads a number from the Xbox's memory. All generated code looks like this, and you don't have to read much of it.

## Step 6: Tell the project about the file

Your project needs a name, and it needs to know where the game's files are. A tool fills that in for you:

```powershell
py -3 -m tools.new_game ..\practice-game --xbe ..\practice-game\game\default.xbe
```

```text
CMake target and exe: practice_game_recomp
filled C:\recomp\practice-game\src\main.c
```

It also makes `recomp.env`, the file with the settings of this game. You'll use that one a lot with a real game.

## Step 7: Give the practice file a start

A real game knows where it starts. The practice file doesn't, so you write a small start for it. **You only do this for practice.**

```powershell
notepad ..\practice-game\src\recomp\gen\practice_start.c
```

Notepad asks if you want to create the file. Choose **Yes**, paste this in, and save:

<!-- file: ../practice-game/src/recomp/gen/practice_start.c -->
```c
/* Practice only: gives the test file a place to start.
   It hands three numbers to the Xbox function and prints the answer. */
#include <stdio.h>
#include "recomp_types.h"

void sub_00011000(void);        /* the Xbox function: adds three numbers */

void xbe_entry_point(void)
{
    PUSH32(g_esp, 30);          /* third number  */
    PUSH32(g_esp, 10);          /* second number */
    PUSH32(g_esp, 2);           /* first number  */
    PUSH32(g_esp, 0);           /* where to return to */
    sub_00011000();
    printf("The Xbox code says: %u\n", g_eax);
}
```

## Step 8: Build it

Go to the project folder and build:

```powershell
cd ..\practice-game
cmake -S . -B build
cmake --build build --config Release
```

The first command finds your compiler and gets the project ready. The second builds it, together with the parts of xboxrecomp that stand in for the Xbox. The first build takes a few minutes, and yellow warnings are normal. At the end you should have:

```text
build\Release\practice_game_recomp.exe
```

## Step 9: Run it

Make a small script that starts the program and shows what it said:

```powershell
notepad play.cmd
```

Paste this in and save:

<!-- file: ../practice-game/play.cmd -->
```bat
@echo off
cd /d "%~dp0"
build\Release\practice_game_recomp.exe > log.txt 2>&1
notepad log.txt
```

Now open `C:\recomp\practice-game` in File Explorer and double-click **play.cmd**. Notepad opens with the log. Most of it is about setting up the Xbox's memory. Near the end you should find:

<!-- run: play.cmd -->
```text
Starting game...
The Xbox code says: 42

Game returned. Cleaning up...
```

**2 + 10 + 30 = 42.** Code that was written for an Xbox just ran as part of a program on your PC.

<details>
<summary>On Linux and macOS</summary>

Make `play.sh` instead of `play.cmd`:

```bash
#!/bin/bash
cd "$(dirname "$0")"
./build/practice_game_recomp > log.txt 2>&1
tail -n 20 log.txt
```

Run it with `bash play.sh`.

</details>

## Try the loop once more

This is the rhythm of the whole project: change something, build, run, look.

1. In `practice_start.c`, change `30` to `50`.
2. Run `cmake --build build --config Release` again.
3. Double-click `play.cmd`. The answer is now 62.

## What's different with a real game

- You type one command, `py -3 start.py`, and it does steps 2 to 8 for you. They take longer and print bigger numbers.
- You don't need Step 7, because a real game has its own start.
- It won't end with a neat answer. It opens a window, gets as far as it can, and stops. Then you find out why.

You can delete the `practice-game` folder now.

**Next:** [[Pick Your Game]]

Something didn't match? See [[Fix a Problem]], or [[Ask for Help]].
