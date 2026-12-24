# Get to the Title Screen

> **Level:** Intermediate · **Read:** 8 min

**A game wakes up in stages. Finish one stage before you work on the next.** `start.py` often gets you through the first few by itself. This page is for the stage where it stopped: what the game is doing there, how it usually gets stuck, and what to try.

Not sure which stage you're at? Look at the last picture you saw and the last lines of `log.txt`, then find the first stage you haven't finished.

## How to try a switch

Most fixes on this page are *switches*: settings that change how xboxrecomp stands in for the Xbox. They're off by default, because each one helps some games and can upset others.

Your game's switches are in one file, `recomp.env`. It lists every switch there is, with a line about what each one does:

```powershell
cd C:\recomp\my-game
notepad recomp.env
```

1. Press Ctrl+F and look for the switch.
2. Take away the `#` in front of it. For example, `#RECOMP_AC97_READY=1` becomes `RECOMP_AC97_READY=1`.
3. Save, and double-click `play.cmd`. You don't have to build anything again.
4. Did the game get further? Keep it. If not, put the `#` back.

`start.py` already tried the most common ones, and turned on those that helped. So start with the switches it can't judge: the ones that only matter later in the game.

When this page lists several switches together, turn all of them on at once, because they only work as a group.

## Stage 1: It starts

**What the game is doing:** setting up its memory and its first threads.

**How it gets stuck:** the tools missed some of its functions, or it crashes.

**What to try:** run `py -3 start.py` again if it still found new functions in its last round (`seed_from_log: 3 new seed(s)`). If the log says `[CRASH]`, go to [[Find Out Why It Crashes]].

**You're done when** the log goes on with many `[KERNEL]` lines, one after another.

## Stage 2: It loads its files

**What the game is doing:** opening its settings, its sounds and its first pictures.

**How it gets stuck:** a file isn't where the game expects it, or the disc answers differently from a real Xbox disc drive.

| What you see | What to try |
|---|---|
| `[FILE] missing` in the log | That file belongs in your `game` folder, but it isn't there. Copy all the files from the disc again |
| A screen that says there is a problem with the disc | `RECOMP_ASYNC_IO=1` |
| It ends right after it starts, and the log says `HalReturnToFirmware` | `RECOMP_DVD_STRUCTURE=1`. The game checks whether it has a real disc in the drive |
| It waits a long time at the start, then goes on | `RECOMP_ETH_LINK=0`. It may be looking for a network |

**You're done when** the log has `[FILE]` lines with the game's own files, and the game doesn't stop right after one of them.

## Stage 3: The first picture

**What the game is doing:** starting its graphics and its sound.

**How it gets stuck:** the window stays black. The game asked the graphics chip or the sound chip a question, and it's still waiting for the answer.

Most games need these three together:

```text
RECOMP_PB_EXEC=1
RECOMP_AC97_READY=1
RECOMP_D3D_DEVICE=<the address in your game>
```

The first one carries out the game's drawing commands. The second one tells the game that the sound chip is ready. The third one answers a game that waits until the graphics chip has caught up. Its address is different for every game, and `start.py` finds it for you. To look for it yourself, see [the graphics wait](Fix-a-Problem#the-graphics-wait).

**Black after that too?** Find out where it waits. Turn these two on:

```text
RECOMP_WATCHDOG_SECS=60
RECOMP_WAIT_LOG=1
```

After 60 seconds, this ends the game and writes a `[WATCHDOG]` report at the end of the log, with every wait that never ended (`[WAIT] still blocked`). [[Ask for Help]] with that report. Turn both off again afterwards, because the first one always ends the game after 60 seconds.

**You're done when** something the game drew is on the screen. A logo counts.

## Stage 4: Logos, movies and loading screens

**What the game is doing:** playing its intro movies and loading the title screen.

| What you see | What to try |
|---|---|
| A black or frozen picture during an intro movie | `RECOMP_SKIP_MOVIES=1`. The game thinks that its movies aren't there, and most games go on without them. Turn it off again once the game runs: in some games, even the menu is a movie |
| A loading screen that never ends | All five of these together: `RECOMP_PB_WALK=dma`, `RECOMP_TITLE_KEVENTS=1`, `RECOMP_PGRAPH_TRAP=1`, `RECOMP_VBLANK=1`, `RECOMP_IO_APC_DEFER=1` |
| The title screen is black, but the game keeps running | `RECOMP_HEAP_RECLAIM=1` |
| It stops at a different place each time you play | `RECOMP_DISPATCH_GATE=1`. It makes the game do one thing at a time, more like the Xbox did. About half of the games we tried needed it |

**Give it time.** One game showed its menu after 45 seconds, another after two and a half minutes. Slow isn't the same as stuck. To let `start.py` wait longer too, run `py -3 start.py --final-secs 300`.

**You're done when** you can see the title screen.

## Stage 5: The menu answers you

**What the game is doing:** waiting for you to press Start.

**How it gets stuck:** it doesn't see a controller. Turn these two on. The first one plugs in a controller, and the second one lets your keyboard act as one:

```text
RECOMP_USB=1
RECOMP_KEYBOARD=1
```

| Key | Controller |
|---|---|
| Enter | Start |
| Backspace | Back |
| Arrow keys | D-pad |
| W, A, S, D | Left stick |
| Z, X, C, V | A, B, X, Y |

A real controller works at the same time. For the other keys, see the [input guide](https://github.com/BearddOddity/xboxrecomp/blob/contribution/src/input/README.md#keyboard--xbox-mapping).

**You're done when** you can move through the menu.

## After the title screen

The rest goes the same way: play until something goes wrong, find out why, fix it. Usually that means sound, saving, a level that crashes or a texture that looks wrong. After that comes the fun part. The code is yours, so you can add widescreen, faster loading, or whatever you miss in the original.

Now is a good moment to [[Put Your Port on GitHub]], if you haven't yet.

## Tips from people who did this

- **Look at the picture, not only at the log.** `best_frame.bmp` tells you in a second whether you reached the title screen.
- **Keep a log of your fixes.** What you saw, what you changed, what happened. After a while the same five or six causes explain most problems.
- **A `FAILED` line isn't always a problem.** Games look for files that were never on the disc. One had about 290 of these lines and still reached its title screen. Worry only if the game stops right after one.
- **Compare with an emulator.** If you're not sure how something should look, run your own copy in [xemu](https://xemu.app/) and compare.

[[Lessons From 17 Games]] has more of these.

**Next:** [[Put Your Port on GitHub]]
