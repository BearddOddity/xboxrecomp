# Recompile Your Game

> **Level:** Beginner · **Time:** 20 min of work, then up to an hour of waiting

**You turn your game's `default.xbe` into a Windows program.** It will probably crash the first time you start it. That's expected, and the pages after this one are about that.

**Before you start**

- Do [[Set Up Your PC]] and [[Practice Without a Game]] first. They take under two hours and save you many more.
- Have a game you own, either as a disc image (an `.iso` file) or as a folder with all the files from the disc.

## Step 1: Make your project folder

```powershell
cd C:\recomp\xboxrecomp
xcopy /E /I templates\new-game ..\my-game
```

You can choose another name than `my-game`. Keep it short and without spaces, and use it wherever this Wiki says `my-game`.

## Step 2: Put the game's files in it

**From a disc image**, unpack it into a folder called `game`. Change the first path to where your disc image is, and keep the quotes:

<!-- swap: D:\Discs\My Game.iso => C:\testgame\crashes.iso -->
```powershell
py -3 -m tools.xiso unpack "D:\Discs\My Game.iso" -o ..\my-game\game
```

It ends by telling you how many files it unpacked.

**From a folder**, copy everything in it to `C:\recomp\my-game\game`.

Either way, you should now have `C:\recomp\my-game\game\default.xbe`. Copy all the files, not only that one: the game loads its pictures, sounds and levels from this folder too.

## Step 3: Tell the project about your game

Open the main file:

```powershell
notepad ..\my-game\src\main.c
```

Find `YOUR_GAME_XBE_PATH` with Ctrl+F. Change that line and the one below it to this, then save:

<!-- edit: ../my-game/src/main.c -->
```c
#define YOUR_GAME_XBE_PATH      "game/default.xbe"
#define YOUR_GAME_DIR            "game"
```

Then give your program its name:

```powershell
notepad ..\my-game\CMakeLists.txt
```

Find `project(your_game_recomp C)`, change it to this, then save:

<!-- edit: ../my-game/CMakeLists.txt -->
```cmake
project(my_game C)
```

Your program will be called `my_game.exe`.

## Step 4: Make the recompile script

On the practice page you ran every step by hand. For a real game you run them again and again, so let a script do it:

```powershell
notepad ..\my-game\recompile.cmd
```

Paste this in and save:

<!-- file: ../my-game/recompile.cmd -->
```bat
@echo off
rem Turns game\default.xbe into C, then builds the .exe.
rem Keep this file in your game's folder, next to the xboxrecomp folder.
set "GAME=%~dp0"
cd /d "%GAME%..\xboxrecomp" || goto stopped
if not exist "%GAME%seeds.json" echo []> "%GAME%seeds.json"

echo.
echo === 1 of 7: Read the game file
py -3 -m tools.xbe_parser "%GAME%game\default.xbe" --json "%GAME%game\default_analysis.json" || goto stopped

echo.
echo === 2 of 7: Add functions that the last run missed
if exist "%GAME%log.txt" if exist tools\disasm\output\functions.json (
  py -3 -m tools.seed_from_log "%GAME%log.txt" "%GAME%game\default.xbe" --functions tools\disasm\output\functions.json --seeds "%GAME%seeds.json" || goto stopped
)

echo.
echo === 3 of 7: Find the functions
py -3 -m tools.disasm "%GAME%game\default.xbe" --seed-functions "%GAME%seeds.json" -v || goto stopped

echo.
echo === 4 of 7: Recognise library code
py -3 -m tools.func_id "%GAME%game\default.xbe" -v || goto stopped

echo.
echo === 5 of 7: Work out how functions pass values
py -3 -m tools.abi_analysis "%GAME%game\default.xbe" -v || goto stopped

echo.
echo === 6 of 7: Translate to C
py -3 -m tools.recomp "%GAME%game\default.xbe" --all --split 250 --split-functions 1000 --exclude-manual "%GAME%src\recomp_manual.c" --gen-dir "%GAME%src\recomp\gen" || goto stopped

echo.
echo === 7 of 7: Build the .exe
cd /d "%GAME%"
rem /MP4 builds four files at a time. /Ob1 and /DEBUG let a crash report name the function that crashed.
cmake -S . -B build -DCMAKE_C_FLAGS_RELEASE="/O2 /Ob1 /DNDEBUG /MP4" -DCMAKE_EXE_LINKER_FLAGS_RELEASE="/DEBUG /INCREMENTAL:NO" || goto stopped
cmake --build build --config Release || goto stopped

echo.
echo Done. Your program is in build\Release.
pause
exit /b 0

:stopped
echo.
echo It stopped here. The lines above say why.
pause
exit /b 1
```

## Step 5: Recompile

Open `C:\recomp\my-game` in File Explorer and double-click **recompile.cmd**. A window opens and works through the seven steps.

| Step | What it does | How long it takes |
|---|---|---|
| 1 | Reads the game file: its title, its parts, what it needs from the Xbox | Seconds |
| 2 | Adds functions that your last run showed were missing. Nothing to do the first time | Seconds |
| 3 | Finds where every function starts and ends | A minute or more |
| 4 | Recognises code from well-known libraries | A minute or more |
| 5 | Works out how functions pass values to each other | A minute or more |
| 6 | Writes everything out as C | A few minutes. Up to 15 for a big game |
| 7 | Builds the C into your `.exe` | A few minutes, or half an hour for a big game on a slower PC |

Yellow warnings during the build are normal. When you see this, you've done it:

<!-- run: ../my-game/recompile.cmd -->
```text
Done. Your program is in build\Release.
```

**`build\Release\my_game.exe` is your game, recompiled.**

If it says `It stopped here`, the lines just above tell you which step stopped and why. Look the message up on [[Fix a Problem]].

## Good to know

- **Run `recompile.cmd` as often as you like.** Later runs are faster, because only the parts that changed are built again.
- **Don't edit the files in `src\recomp\gen`.** They are made new every time. Your own fixes go in `src\recomp_manual.c`, where they are safe. [[Find Out Why It Crashes]] shows how.
- **`seeds.json` is the list of functions that were missed at first.** The script keeps it up to date. Leave it in your project folder.
- **Want real function names?** By default every function is called something like `sub_001A3F50`. The free program Ghidra can put real names on some of them. See the [Ghidra guide](https://github.com/sp00nznet/xboxrecomp/blob/v0.19.0/tools/ghidra_naming/README.md).

Want to know why each option is there? The [long walkthrough](https://github.com/sp00nznet/xboxrecomp/blob/v0.19.0/docs/GETTING_STARTED.md) explains all of them.

**Next:** [[Run Your Game]]
