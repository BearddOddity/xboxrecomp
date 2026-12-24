# Get to the Title Screen

> **Level:** Intermediate · **Read:** 8 min

**A game wakes up in stages. Finish one stage before you work on the next.** For each stage, this page says what the game is doing, how it usually gets stuck, and what to try.

Not sure which stage you're at? Look at the last picture you saw and the last lines of `log.txt`, then find the first stage you haven't finished.

## How to try a switch

Most fixes on this page are *switches*: settings that change how xboxrecomp stands in for the Xbox. They're off by default, because each one helps some games and can upset others.

1. Open `play.cmd` in Notepad.
2. Add the switch on its own line, above the line that starts the game. For example: `set RECOMP_AC97_READY=1`
3. Save, and double-click `play.cmd`.
4. Did the game get further? Keep the line. If not, remove it.

Try one at a time. When this page lists several switches together, add all of them at once, because they only work as a group.

## Stage 1: It starts

**What the game is doing:** setting up its memory and its first threads.

**How it gets stuck:** the tools missed some of its functions. The log says `[ICALL] Failed to resolve VA` or `not found in dispatch`, or the game stops at once with nothing special in the log.

**What to try:** run `recompile.cmd`, then `play.cmd`. Step 2 of the script tells you how many functions it added. Repeat until it adds none. Most games need a few rounds of this.

**You're done when** the log goes on with many `[KERNEL]` lines, one after another.

## Stage 2: It loads its files

**What the game is doing:** opening its settings, its sounds and its first pictures.

**How it gets stuck:** a file isn't where the game expects it, or the disc answers differently from a real Xbox disc drive.

| What you see | What to try |
|---|---|
| `[FILE] missing` in the log | That file belongs in your `game` folder, but it isn't there. Copy all the files from the disc again |
| A screen that says there is a problem with the disc | `set RECOMP_ASYNC_IO=1` |
| It waits a long time at the start, then goes on | It may be looking for a network. Try `set RECOMP_ETH_LINK=0` |

**You're done when** the log has `[FILE]` lines with the game's own files, and the game doesn't stop right after one of them.

## Stage 3: The first picture

**What the game is doing:** starting its graphics and its sound.

**How it gets stuck:** the window stays black. The game asked the graphics chip or the sound chip a question, and it's still waiting for the answer.

**Try these two together first.** Most games need them:

```bat
set RECOMP_PB_EXEC=1
set RECOMP_AC97_READY=1
```

The first one carries out the game's drawing commands. The second one tells the game that the sound chip is ready. Many games refuse to start without that.

**Still black?** Then the game is probably waiting for the graphics chip to catch up, and nothing answers it. [The graphics wait](Fix-a-Problem#the-graphics-wait) has a small script that finds the place in your game, and gives you the line to add.

**Black after that too?** Find out where it waits:

```bat
set RECOMP_WATCHDOG_SECS=60
```

After 60 seconds, this ends the game and writes a `[WATCHDOG]` report at the end of the log. [[Ask for Help]] with that report: it shows which part of the game is waiting. Take the line out again afterwards, because it always ends the game after 60 seconds.

**You're done when** something the game drew is on the screen. A logo counts.

## Stage 4: Logos, movies and loading screens

**What the game is doing:** playing its intro movies and loading the title screen.

| What you see | What to try |
|---|---|
| A black or frozen picture during an intro movie | Look in the log for the last `.xmv`, `.bik`, `.sfd` or `.wmv` file. Move that one movie out of the `game` folder for now. Most games skip a movie they can't find |
| A loading screen that never ends | All four of these together: `set RECOMP_PB_WALK=dma`, `set RECOMP_TITLE_KEVENTS=1`, `set RECOMP_PGRAPH_TRAP=1`, `set RECOMP_VBLANK=1` |
| The title screen is black, but the game keeps running | `set RECOMP_HEAP_RECLAIM=1` |
| It stops at a different place each time you play | `set RECOMP_DISPATCH_GATE=1`. It makes the game do one thing at a time, more like the Xbox did. It helped about half of the games we tested |

**Give it time.** Some games need more than a minute to reach their menu. Slow isn't the same as stuck.

**You're done when** you can see the title screen.

## Stage 5: The menu answers you

**What the game is doing:** waiting for you to press Start.

**How it gets stuck:** it doesn't see a controller. An Xbox controller is a USB device, and in this release you plug it in yourself:

1. Open `src\main.c` and find `g_xbox_mem_offset = xbox_GetMemoryOffset();`. Add this line below it:
   ```c
   { extern void xbox_OhciInit(void); xbox_OhciInit(); }   /* plug in the controller */
   ```
2. Add these switches to `play.cmd`. The second one lets your keyboard act as controller 1:
   ```bat
   set RECOMP_USB=1
   set RECOMP_KEYBOARD=1
   ```
3. Run `recompile.cmd`, then `play.cmd`.

| Key | Controller |
|---|---|
| Enter | Start |
| Backspace | Back |
| Arrow keys | D-pad |
| W, A, S, D | Left stick |
| Z, X, C, V | A, B, X, Y |

A real controller works at the same time. For the other keys, see the [input guide](https://github.com/sp00nznet/xboxrecomp/blob/v0.19.0/src/input/README.md#keyboard--xbox-mapping).

**You're done when** you can move through the menu.

## After the title screen

The rest goes the same way: play until something goes wrong, find out why, fix it. Usually that means sound, saving, a level that crashes or a texture that looks wrong. After that comes the fun part. The code is yours, so you can add widescreen, faster loading, or whatever you miss in the original.

Now is a good moment to [[Put Your Port on GitHub]], if you haven't yet.

## Tips from people who did this

- **Keep a log of your fixes.** What you saw, what you changed, what happened. After a while the same five or six causes explain most problems.
- **A `FAILED` line isn't always a problem.** Games look for files that were never on the disc. One had about 290 of these lines and still reached its title screen. Worry only if the game stops right after one.
- **Compare with an emulator.** If you're not sure how something should look, run your own copy in [xemu](https://xemu.app/) and compare.
- **Doing something by hand for the third time?** Ask on Discord. Someone may have a tool for it, or it could become one.

**Next:** [[Put Your Port on GitHub]]
