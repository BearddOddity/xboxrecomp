# Run Your Game

> **Level:** Beginner · **Time:** 15 min for your first round

**You start your game yourself, read the log it leaves behind, and work out what to do next.** You'll go through this many times, and it gets quick.

## Step 1: Make a start script

In your project folder, `C:\recomp\my-game`, make a file called `play.cmd`:

```powershell
cd C:\recomp\my-game
notepad play.cmd
```

Paste this in and save:

<!-- file: ../my-game/play.cmd -->
```bat
@echo off
rem Starts the game, then shows what it wrote in its log.
cd /d "%~dp0"
build\Release\my_game_recomp.exe > log.txt 2>&1
notepad log.txt
```

<details>
<summary>On Linux and macOS</summary>

Make `play.sh` instead, and run it with `bash play.sh`:

```bash
#!/bin/bash
cd "$(dirname "$0")"
./build/my_game_recomp > log.txt 2>&1
tail -n 40 log.txt
```

</details>

## Step 2: Start it

<!-- run: ../my-game/play.cmd -->
Double-click **play.cmd**, and give the game a minute or two. The window opens as soon as the game sets up its picture, and some games take a while to show anything in it.

When the game stops, Notepad opens the log. If the game keeps running, close its window to end it. If there is no window to close, end `my_game_recomp.exe` in Task Manager (Ctrl+Shift+Esc).

## Step 3: Read the log from the bottom

The last lines matter most, because they show what happened just before the game stopped.

| In the log | What it means |
|---|---|
| `[ENV]` at the top | The switches that are on for this game. They come from the file `recomp.env` |
| Lines about memory, below that | xboxrecomp is setting up the Xbox's memory. A `WARNING` here is worth reading |
| `[KERNEL]` | The game asked the Xbox's system software for something |
| `[ICALL] Failed to resolve VA 0x...` | The game wanted to use a function that the tools missed |
| `[CRASH]` | The game did something that couldn't work, and stopped |

## Step 4: Decide what to do next

| What happened | What to do |
|---|---|
| **You see a picture.** A logo, a loading screen, anything | Wonderful. Go to [[Get to the Title Screen]] |
| **The log says `Failed to resolve VA` or `not found in dispatch`** | Run `py -3 start.py` again. It reads the logs and adds the missing functions |
| **The log says `[CRASH]`** | Go to [[Find Out Why It Crashes]] |
| **The window stays black and the game keeps running** | The game is waiting for something. Go to [Stage 3 on the title screen page](Get-to-the-Title-Screen#stage-3-the-first-picture) |
| **It stops right away, without a crash or a window** | Run `py -3 start.py` once more, then play. Still the same? See [[Fix a Problem]] |
| **A box says `Failed to load default.xbe`** | The game's files aren't where the project looks. Check that `game\default.xbe` is in your project folder |

## The loop

This is how every port moves forward:

1. **Play.** See how far the game gets.
2. **Read** the end of the log.
3. **Change one thing.** Turn on a switch, or write a small fix.
4. **Play again.** Did it get further? Keep the change. If it didn't, take the change out.

> [!TIP]
> Keep a notes file in your project folder. For each change, write what you saw, what you changed, and what happened. After a few weeks, most of the problems you meet are ones you've already solved once.

**Next:** [[Get to the Title Screen]]
