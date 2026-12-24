# How It Works

> **Level:** Beginner · **Read:** 5 min

**xboxrecomp writes the game's Xbox code out again as C, and gives that C something to stand on: a set of parts that act like an Xbox.** You build the two together, and get one normal program for your PC.

## From .xbe to .exe

| Step | What happens | The tool |
|---|---|---|
| **Read** | Opens the `.xbe` and lists what is in it: its parts, its start point, and what it needs from the Xbox | `xbe_parser` |
| **Find** | Goes through the code, and works out where every function starts and ends | `disasm` |
| **Recognise** | Spots code that many games share, such as Microsoft's own libraries | `func_id` |
| **Work out** | Finds out how functions pass values to each other | `abi_analysis` |
| **Translate** | Writes every function as C | `recomp` |
| **Build** | Turns the C into a program, together with the parts that act like an Xbox | CMake and your compiler |

`start.py` runs all of these for you, and then tries out which settings your game needs. [[What Each Tool Does]] says more about each one.

## One function, before and after

This is Xbox code that adds two numbers, the way a processor sees it:

```asm
mov  eax, [ebp+8]
add  eax, [ebp+0Ch]
ret
```

This is the same function after the translation:

```c
eax = MEM32(ebp + 8);
eax = eax + MEM32(ebp + 0xC);
esp += 4; return;
```

Every instruction becomes a line or two of C that does exactly the same. The processor's registers (`eax`, `ebp`, `esp`) become variables, and the Xbox's memory becomes one big block that `MEM32` reads from. It isn't pretty, but it's real code: you can read it, change it, and build it again.

## What stands in for the Xbox

The game's code keeps asking for things that only an Xbox has. These parts of xboxrecomp answer:

| On an Xbox | On your PC |
|---|---|
| 64 MB of memory, with everything at fixed addresses | The same 64 MB, at the same addresses |
| The system software (the *kernel*): files, threads, clocks | Your own system does it, through a translator |
| The graphics chip | Your graphics card, or a copy of the chip written in software |
| The sound chip | A copy of the chip written in software |
| Controllers | Your controller or your keyboard |
| Movie files | Your system's own video player |

There is no emulator in your `.exe`. The game's own code runs directly on your processor.

## Why it doesn't work the first time

- **Some functions are missed.** Many functions are only called through an address that the game works out while it runs. No tool can see all of those in advance. Your log shows which ones were missing, and `start.py` adds them.
- **The hardware doesn't answer yet.** The game asks the graphics chip or the sound chip a question, and waits. Switches and small fixes give it an answer.
- **Timing is different.** An Xbox has one processor, and does one thing at a time. A PC does many at once, and some games aren't ready for that.
- **Something isn't there yet.** No two games use the Xbox in the same way, and now and then one needs a part that nobody has written yet.

Fixing these, one by one, is what [[Get to the Title Screen]] is about.

## Is this better than an emulator?

It's different. Both are good to have.

| | An emulator, such as xemu | A recompiled port |
|---|---|---|
| **What it is** | One program that plays many games | One program for one game |
| **How it runs the game** | Acts out a whole Xbox while you play | The game's code is already PC code |
| **Work for each game** | Usually none | A lot |
| **What you can change** | Little | Everything: you have the code |

Microsoft did something similar when the Xbox 360 played original Xbox games. A [study of how that worked](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/ms-fusion-recompiler.md) is part of the docs.

## Read more

- [How Xbox memory is rebuilt](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/memory-layout.md)
- [How registers become C](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/register-model.md)
- [Functions that are called by address](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/indirect-calls.md), the hardest part of any port
- [How graphics are translated](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/d3d-translation.md)

**Next:** [[Lessons From 17 Games]]
