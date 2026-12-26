# Recompile Your Game

> **Level:** Beginner · **Time:** 10 min of work, then up to an hour of waiting

**One command turns your game's `default.xbe` into a program for your PC, starts it, and finds the settings that get it furthest.** It may still crash or get stuck. That's expected, and the pages after this one are about that.

**Before you start**

- Do [[Set Up Your PC]] and [[Practice Without a Game]] first. They take under two hours and save you many more.
- Have a game you own, either as a disc image (an `.iso` file) or as a folder with all the files from the disc.

## Step 1: Make your project folder

```powershell
cd C:\recomp\xboxrecomp
xcopy /E /I templates\new-game ..\my-game
```

You can choose another name than `my-game`. Keep it short and without spaces, and use it wherever this Wiki says `my-game`. Your program gets its name from this folder too.

## Step 2: Put the game's files in it

**From a disc image**, unpack it into a folder called `game`. Change the first path to where your disc image is, and keep the quotes:

<!-- swap: D:\Discs\My Game.iso => C:\testgame\crashes.iso -->
```powershell
py -3 -m tools.xiso unpack "D:\Discs\My Game.iso" -o ..\my-game\game
```

It ends by telling you how many files it unpacked.

**From a folder**, copy everything in it to `C:\recomp\my-game\game`.

Either way, you should now have `C:\recomp\my-game\game\default.xbe`. Copy all the files, not only that one: the game loads its pictures, sounds and levels from this folder too.

## Step 3: Start

Close other big programs, then type:

<!-- swap: py -3 start.py => py -3 start.py --secs 3 --final-secs 4 -->
```powershell
cd ..\my-game
py -3 start.py
```

This is what it does. You don't have to do anything while it works. Windows with your game open and close by themselves: leave them alone.

| It says | What it's doing | How long it takes |
|---|---|---|
| `setup check` | Looks if your PC has everything, and says how to fix what's missing | Seconds |
| `filled ...` | Fills in your project with what it reads from your game | Seconds |
| `tools.disasm` to `tools.recomp` | Finds the game's functions, and writes them out as C | A few minutes |
| `tools.build_watch` | Builds the C into your program | 10 to 30 minutes the first time |
| `tools.env_probe` | Starts the game again and again, each time with another *switch* turned on, and keeps the ones that help | 15 to 30 minutes |
| `seed_from_log` | Adds functions that were missed at first, and goes round again | Seconds, then another round |

A *switch* is a setting that changes how xboxrecomp stands in for the Xbox. Some games need none, most need a few.

When you see this, it's done:

```text
Done. The switches this game needs are in recomp.env.
```

**`build\Release\my_game_recomp.exe` is your game, recompiled.**

## Step 4: See how far it got

The last lines of each round tell you:

| Line | What it means |
|---|---|
| `Helped:` and some names that start with `RECOMP_` | These switches got the game further. They're on from now on |
| `No switch got the game further` | The game stops before any of them matters. Often that's a crash |
| `alive 30 files 41 lit 85 flips 212 threads 9` | The game ran for 30 seconds, opened 41 files, showed a picture that is 85% not black, drew 212 times, and started 9 threads. Higher is better |
| `CRASH` | It crashed. That's for later |

Did your game draw something? Then the line under `Done.` says where the last picture is. In File Explorer, open `C:\recomp\my-game\first_boot`, then the `round` folder with the highest number, then `logs`, and double-click **best_frame.bmp**.

| You see | Go to |
|---|---|
| A title screen or a menu | Wow. [[Run Your Game]], and play it yourself |
| A logo, a movie or a loading screen | [[Run Your Game]], then [[Get to the Title Screen]] |
| Nothing but black, or it says `It drew no picture yet` | [[Run Your Game]], and read what its log says |

## Good to know

- **Run `py -3 start.py` as often as you like.** It never changes a file that you edited, and later rounds go faster.
- **Did your game need longer to show something?** Some games take minutes. Give the last run five minutes with `py -3 start.py --final-secs 300`.
- **Work on one game at a time.** The tools keep their notes in the xboxrecomp folder, and a second game would mix them up.
- **Don't edit the files in `src\recomp\gen`.** They are made new every time. Your own fixes go in `src\recomp_manual.c`, where they are safe. [[Find Out Why It Crashes]] shows how.
- **`config\seed_functions.json` is the list of functions that were missed at first.** The tools keep it up to date. Leave it in your project.
- **Want real function names?** By default every function is called something like `sub_001A3F50`. The free program Ghidra can put real names on some of them. See the [Ghidra guide](https://github.com/BearddOddity/xboxrecomp/blob/contribution/tools/ghidra_naming/README.md).

Want to do each step yourself, or know why each option is there? The [long walkthrough](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/GETTING_STARTED.md) explains all of them.

**Next:** [[Run Your Game]]
