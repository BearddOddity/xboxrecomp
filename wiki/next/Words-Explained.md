# Words Explained

> **Level:** Everyone · **Use:** look up a word

**Every technical word on these pages, in plain language.** You don't need to learn this list. Come back when you meet a word you don't know.

## About your game

| Word | What it means |
|---|---|
| **.xbe** | An Xbox program, like an `.exe` on Windows. A game's main one is always called `default.xbe` |
| **Disc image** (`.iso`, XISO) | One file that holds everything on a game disc |
| **Kernel** | The Xbox's own system software. Games ask it for files, memory and time |
| **Kernel import** | One thing a game asks the kernel for. Each has a number, called an *ordinal* |
| **XDK** | The kit from Microsoft that games were made with. Parts of it are inside every game: `D3D` for graphics, `DSOUND` for sound |
| **Engine** | The code that a game is built on. Many games share one, such as RenderWare |
| **Section** | A part of the `.xbe`. `.text` holds the main code, `.data` holds values |

## About recompiling

| Word | What it means |
|---|---|
| **Recompile** | To turn a finished program back into code, and build a new program from it |
| **Static** | All at once, before you play. An emulator does its work while you play |
| **Function** | A small piece of a program that does one job |
| **Generated code** | The C that xboxrecomp writes. It's in `src\recomp\gen` |
| **Translate**, or *lift* | To write the Xbox's processor code out as C |
| **Toolkit**, or *SDK* | Another name for xboxrecomp as a whole: the tools, and the parts that act like an Xbox |
| **Runtime** | The parts of xboxrecomp that act like an Xbox while your game runs |
| **Starter project** | The folder you copy for each new game, `templates\new-game` |
| **Port** | A game that was made for one system and now runs on another |
| **Seed** | The address of a function that the tools missed, so that they include it next time |

## About running and fixing

| Word | What it means |
|---|---|
| **Address**, or *VA* | A place in the Xbox's memory, written like `0x001A3F50` |
| **Register** | One of the few storage slots inside the processor: `eax`, `ecx` and so on |
| **Pointer** | A value that holds an address: it says where something is |
| **Stack** | The memory where functions keep their notes, and the way back to who called them |
| **Heap** | The memory that a game borrows and gives back while it runs |
| **Thread** | One line of work inside a program. Most games have several at once |
| **Crash** | The program tried something impossible, and stopped |
| **Stub** | A function that does nothing and returns. You use one to skip something |
| **Manual override** | A function you write yourself, which replaces the generated one |
| **ICALL**, *indirect call* | A call to a function whose address the game works out while it runs. The tools can't see these in advance |
| **Dispatch table** | The list that says which C function belongs to which Xbox address |
| **Switch** | A setting that starts with `RECOMP_`. Your game reads it when it starts |
| **`recomp.env`** | The file with the switches of your game. A `#` in front of one means that it's off |
| **Watchdog** | A timer that ends the game and reports where it was |
| **Log** | The text that the game writes while it runs. `play.cmd` saves it as `log.txt` |
| **First boot** | The first time a game runs on your PC. `start.py` does it for you, and leaves its results in the folder `first_boot` |

## About graphics and sound

| Word | What it means |
|---|---|
| **NV2A** | The Xbox's graphics chip |
| **D3D**, *Direct3D* | The library that games use to draw |
| **Pushbuffer** | The list of drawing commands that a game leaves for the graphics chip |
| **Fence**, *semaphore* | A number that the graphics chip raises when it finishes work. Games wait for it |
| **Vblank** | The moment when the screen has finished a picture, 60 times a second. Many games set their speed by it |
| **Frame buffer** | The memory that holds the picture on the screen |
| **APU**, *MCPX* | The Xbox's sound chip |
| **AC'97** | The part that sends sound to your speakers. Many games won't start until it answers |
| **`.xmv`, `.bik`, `.sfd`** | Kinds of movie files that games use for intros |

## About tools and Git

| Word | What it means |
|---|---|
| **Terminal** | A window where you type commands |
| **Compiler** | The program that turns C into an `.exe`. On Windows that's the one in Visual Studio |
| **CMake** | The program that prepares the build for the compiler |
| **Repository**, or *repo* | A project folder with its whole history, usually on GitHub |
| **Commit** | One saved version of your project, with a note about what changed |
| **Branch** | A separate line of versions, so that changes don't mix |
| **Fork** | Your own copy of someone else's project on GitHub |
| **Pull request** | A question to a project: "would you like to take this change?" |
| **Ghidra**, **IDA** | Programs for studying how a finished program works |

**Next:** [[Common Questions]]
