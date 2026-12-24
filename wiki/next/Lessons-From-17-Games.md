# Lessons From 17 Games

> **Level:** Beginner · **Read:** 6 min

**We took 17 Xbox games from a fresh `default.xbe` as far as xboxrecomp could get them. 11 reached a title screen or a menu.** This is what we learned, so that your first game goes faster.

The games are only examples. Everything on this page can happen with any game.

## How far they got

| Result | Games |
|---|---|
| **Title screen or menu** (11) | Backyard Wrestling 1 and 2, 50 Cent: Bulletproof, Constantine, Fallout: Brotherhood of Steel, Van Helsing, Marvel Nemesis, Red Dead Revolver, Wreckless, True Crime: New York City, X-Men Legends |
| **Stuck before that** (6) | Burnout 3, Halo, Hulk and three Lord of the Rings games |

Most of the 11 needed no code at all. `start.py` found the switches, and that was enough.

## What to expect

- **The first build takes 11 to 26 minutes.** Later ones take 1 to 9 minutes.
- **Every game has functions that the tools miss at first,** usually 2 to 7. `start.py` adds them.
- **Almost every game needs the same three switches:** `RECOMP_PB_EXEC=1`, `RECOMP_AC97_READY=1` and `RECOMP_D3D_DEVICE`.
- **About half of them need `RECOMP_DISPATCH_GATE=1`,** which makes the game do one thing at a time.

## The lessons

### 1. A black window nearly always means that the game is waiting

The game gave work to the graphics chip, and waits until it's done. There is no such chip in your PC, so nobody answers. `RECOMP_D3D_DEVICE` does. `start.py` finds the right address for it.

### 2. Fix one thing, and the next thing shows up

Once the graphics wait is answered, the game starts its sound. If nothing answers there either, it crashes. That looks like a step back, but it's a step forward. This is why the three switches belong together.

### 3. Some switches only work as a team

The loading screen that never ends needed five switches at the same time. Each one alone did nothing. If you try switches one by one, you'll never find that. `start.py` tries the known groups for you.

### 4. Movies are where many games get stuck

Four games stopped at an intro movie. `RECOMP_SKIP_MOVIES=1` tells the game that its movies aren't there, and most games go on. But look at the picture afterwards: in one game, the main menu is a movie too.

### 5. Slow is not stuck

One game showed its menu after 45 seconds. Another one sat on a copyright screen for two and a half minutes, and then said "Press Start". Wait before you decide that a game is frozen.

### 6. Look at the picture

A game can draw 3,000 pictures that are all black. The numbers look great, and the screen shows nothing. `best_frame.bmp` tells you the truth in a second.

### 7. A missing file is often fine

Games look for optional files in several places. One game failed to find about 290 files, and still reached its title screen. It only matters when the game stops right after one.

### 8. Write a fix that helps every game

If you find something that xboxrecomp itself does wrong, fix it there and not only for your game. The next person's game probably needs it too. See [[Share Your Fixes]].

## Still unsolved

Nobody has solved these yet. If you like puzzles, start here:

| What happens | What we know |
|---|---|
| The menu shows, but the words on its buttons don't | Something about how the game draws text |
| Black after the intro movie, while the game keeps running | The game uses drawing commands that aren't there yet |
| The game waits for a signal that never comes, while it loads | No switch helps so far |
| It crashes at the start, in a thread that takes work from a list | The list holds `-1` where a function's address should be |
| The loading bar stops | The game opened its music, and nobody plays it |

Did you find something out? Tell people on [Discord](https://discord.gg/CRpzGWZFcu).

**Next:** [[Game Switches]]
