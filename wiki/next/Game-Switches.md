# Game Switches

> **Level:** Beginner · **Use:** look up a switch

**A switch changes how xboxrecomp stands in for the Xbox, without building anything again.** Almost all of them are off until you turn them on, because each one helps some games and can upset others.

## How to turn one on

The switches live in `recomp.env`, a file in your game's folder. It has every one of them, each with a line that says what it does. Open it:

```powershell
cd C:\recomp\my-game
notepad recomp.env
```

A `#` in front of a line means that the switch is off:

```text
#RECOMP_AC97_READY=1
```

**Take away the `#`, save, and start the game again.** To turn it off, put the `#` back. Writing `=0` doesn't work for all of them.

The log shows which switches are on. They're the lines at the top that start with `[ENV]`.

> [!TIP]
> Do you only want to try something once? Type `$env:RECOMP_AC97_READY = "1"` in PowerShell, and start the game from that window. What you type there wins over `recomp.env`, until you close the window.

## Which ones does my game need?

`start.py` finds the most common ones for you: it tries them one by one, and keeps what gets the game further. Is your game still stuck after that? Then try these yourself. Keep a switch if the game runs longer, opens more files, or draws more.

| You see | Turn on |
|---|---|
| A black window | `RECOMP_PB_EXEC=1` and `RECOMP_AC97_READY=1`, together |
| A black or frozen screen during an intro movie | `RECOMP_SKIP_MOVIES=1`, for now |
| A loading screen that never ends | `RECOMP_PB_WALK=dma`, `RECOMP_TITLE_KEVENTS=1`, `RECOMP_PGRAPH_TRAP=1` and `RECOMP_VBLANK=1`, all four together |
| It stops at a different place each time | `RECOMP_DISPATCH_GATE=1` |

[[Get to the Title Screen]] goes through all of this in order.

## Window and sound

| Switch | What it does |
|---|---|
| `RECOMP_FB_WINDOW=1` | Opens a window with the game's picture. This one is on from the start |
| `RECOMP_WINDOW_SCALE=3` | Makes the window bigger or smaller, from 1 to 8. Without it, the size is 2 |
| `RECOMP_FULLSCREEN=1` | Starts in full screen. Alt+Enter also switches |
| `RECOMP_SKIP_MOVIES=hold` | Hold the A button for a second to skip a movie |
| `RECOMP_MUTE=1` | Turns the sound off for you. The game doesn't notice |
| `RECOMP_SAVE_DIR=C:\recomp\saves` | Puts saved games in this folder |

## Getting past a stuck point

| Switch | What it does |
|---|---|
| `RECOMP_PB_EXEC=1` | Carries out the game's drawing commands |
| `RECOMP_D3D_DEVICE=0x00235528` | Answers a game that waits for the graphics chip. The number is different for each game: [here's how to find it](Fix-a-Problem#the-graphics-wait) |
| `RECOMP_AC97_READY=1` | Tells the game that the sound chip is ready, and gives it one to talk to |
| `RECOMP_ASYNC_IO=1` | Reads from the disc take a moment, as on a real Xbox. Helps when the game says there's a problem with the disc |
| `RECOMP_IO_APC_DEFER=1` | Tells the game that a file is ready a moment later, as on a real Xbox. Helps when it stops right after reading a file |
| `RECOMP_SKIP_MOVIES=1` | Acts as if the game's movies aren't there. Helps when one of them gets stuck |
| `RECOMP_DVD_STRUCTURE=1` | Answers a game that checks whether it has a real disc. Without the answer, such a game ends right away |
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
| `RECOMP_GPU_BACKEND=d3d11` | Your graphics card does the drawing, which can be much faster. It needs `RECOMP_PB_EXEC=1` too. Windows only |
| `RECOMP_FLIP_PACING=1` | Stops the game from running too fast. It needs `RECOMP_VBLANK=1` too |
| `RECOMP_VBLANK=paced` | Like `RECOMP_VBLANK=1`, but exactly 60 times a second |

## Controllers

[Stage 5](Get-to-the-Title-Screen#stage-5-the-menu-answers-you) of [[Get to the Title Screen]] has the keys.

| Switch | What it does |
|---|---|
| `RECOMP_USB=1` | Plugs in a controller. The others need this one too |
| `RECOMP_KEYBOARD=1` | Your keyboard works as controller 1 |
| `RECOMP_USB_PADS=2` | Plugs in more controllers, up to 4 |
| `RECOMP_HID=auto` | Also finds the 2026 Steam Controller. Windows only |
| `RECOMP_HID=generic` | Also finds older joysticks and gamepads that most games no longer know. Windows only |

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

There are more than 120 switches, and most are for very special cases. The [full list](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/runtime/environment-variables.md) has every one.

**Next:** [[What Each Tool Does]]
