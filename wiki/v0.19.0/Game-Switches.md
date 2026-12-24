# Game Switches

> **Level:** Beginner · **Use:** look up a switch

**A switch changes how xboxrecomp stands in for the Xbox, without building anything again.** Almost all of them are off until you turn them on, because each one helps some games and can upset others.

## How to turn one on

Add a line to `play.cmd`, above the line that starts the game:

```bat
set RECOMP_AC97_READY=1
```

Save, and double-click `play.cmd`. **To turn a switch off, take its line out.** Writing `=0` doesn't work for all of them.

Do you start the game from PowerShell instead? There it's `$env:RECOMP_AC97_READY = "1"`, and it stays on until you close the window.

## Which ones does my game need?

Nobody can tell in advance. Try one, and keep it if the game gets further: it runs longer, opens more files, or draws more. These help most often:

| You see | Turn on |
|---|---|
| A black window | `RECOMP_PB_EXEC=1` and `RECOMP_AC97_READY=1`, together |
| A loading screen that never ends | `RECOMP_PB_WALK=dma`, `RECOMP_TITLE_KEVENTS=1`, `RECOMP_PGRAPH_TRAP=1` and `RECOMP_VBLANK=1`, all four together |
| It stops at a different place each time | `RECOMP_DISPATCH_GATE=1` |

[[Get to the Title Screen]] goes through all of this in order.

## Window and sound

| Switch | What it does |
|---|---|
| `RECOMP_FB_WINDOW=1` | Opens a window with the game's picture. Without it, you see nothing |
| `RECOMP_WINDOW_SCALE=3` | Makes the window bigger or smaller, from 1 to 8. Without it, the size is 2 |
| `RECOMP_FULLSCREEN=1` | Starts in full screen. Alt+Enter also switches |
| `RECOMP_MUTE=1` | Turns the sound off for you. The game doesn't notice |
| `RECOMP_SAVE_DIR=C:\recomp\saves` | Puts saved games in this folder |

## Getting past a stuck point

| Switch | What it does |
|---|---|
| `RECOMP_PB_EXEC=1` | Carries out the game's drawing commands |
| `RECOMP_AC97_READY=1` | Tells the game that the sound chip is ready, and gives it one to talk to |
| `RECOMP_ASYNC_IO=1` | Reads from the disc take a moment, as on a real Xbox. Helps when the game says there's a problem with the disc |
| `RECOMP_HEAP_RECLAIM=1` | Lets the game use memory again that it gave back. Helps when a title screen stays black |
| `RECOMP_ETH_LINK=0` | Tells the game that no network cable is plugged in. Helps when it waits for a network |
| `RECOMP_DISPATCH_GATE=1` | The game does one thing at a time, like on an Xbox. Helped about half of the games we tested |
| `RECOMP_GUEST_LOCK=1` | Another way to do one thing at a time. Try it if the one above doesn't help |

**These four belong together.** Turn them all on or all off, because one alone does nothing or gets the game stuck:

| Switch | What it does |
|---|---|
| `RECOMP_PB_WALK=dma` | Reads the drawing commands the way the graphics chip does |
| `RECOMP_TITLE_KEVENTS=1` | Makes signals work that the game sets up by itself |
| `RECOMP_PGRAPH_TRAP=1` | Lets the graphics chip call the game back. Windows only |
| `RECOMP_VBLANK=1` | Tells the game each time the screen starts a new picture |

## Speed

| Switch | What it does |
|---|---|
| `RECOMP_FLIP_PACING=1` | Stops the game from running too fast. It needs `RECOMP_VBLANK=1` too |
| `RECOMP_VBLANK=paced` | Like `RECOMP_VBLANK=1`, but exactly 60 times a second |

## Controllers

These need [one line in your `main.c`](Get-to-the-Title-Screen#stage-5-the-menu-answers-you) first.

| Switch | What it does |
|---|---|
| `RECOMP_USB=1` | Plugs in a controller |
| `RECOMP_KEYBOARD=1` | Your keyboard works as controller 1 |
| `RECOMP_USB_PADS=2` | Plugs in more controllers, up to 4 |

## Finding out what's wrong

These don't fix anything. They write more in the log, or stop the game at the right place.

| Switch | What it does |
|---|---|
| `RECOMP_WATCHDOG_SECS=60` | Ends the game after this many seconds, and writes where it was |
| `RECOMP_WAIT_LOG=1` | Notes every time the game waited for half a second or more |
| `RECOMP_STUB_LOG=1` | Notes each function that was skipped because the tools couldn't find it |
| `RECOMP_TRAP_NULL=1` | Stops the game at the moment it uses an empty address |
| `RECOMP_UNIMPL_TRAP=1` | Stops the game at the first instruction that couldn't be translated |
| `RECOMP_WATCH=0x004D5370` | Shows which function changes the value at this address |
| `RECOMP_MISSING_FILES=all` | Lists every file that the game looked for and didn't find |
| `RECOMP_FB_DUMP=picture` | Saves what the game draws as a picture file, every 10 seconds |

## All the others

There are more than 120 switches, and most are for very special cases. The [full list](https://github.com/sp00nznet/xboxrecomp/blob/v0.19.0/docs/runtime/environment-variables.md) has every one.

**Next:** [[What Each Tool Does]]
