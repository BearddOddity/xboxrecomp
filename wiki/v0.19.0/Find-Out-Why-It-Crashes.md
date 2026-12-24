# Find Out Why It Crashes

> **Level:** Intermediate · **Time:** 30 min for your first fix

**A crash report names the function that went wrong. You look at what that function was doing, and give the game a way past it.** Every port is built out of small fixes like this one.

You need to read a little C for this page. You don't need to understand the whole game, only one small function at a time.

## Step 1: Fix missing functions first

Look through `log.txt` for `Failed to resolve VA` or `not found in dispatch`. Do you see them? Double-click `recompile.cmd`, then `play.cmd`, before you do anything else.

<!-- run: ../my-game/recompile.cmd -->
<!-- see: seeds: 1 (+1) -->
<!-- run: ../my-game/play.cmd -->

The game skips a function that is missing. Whatever that function should have prepared isn't there, and that is often the reason for the crash that follows.

## Step 2: Read the crash report

The report is at the end of `log.txt`, and it starts with `[CRASH]`:

<!-- swap: 001A3F50 => 00011030 -->
<!-- swap: 0x001B2C4E => 0x0001101E -->
<!-- again: ../my-game/play.cmd -->
```text
[CRASH] Access violation at RIP=0x..., fault addr=0x...CDD5 (read)
  Xbox regs: eax=0x00000007 ecx=0xCDCDCDCD edx=0x00000000 esp=0x00F7FFE4
  Xbox regs: ebx=0x00000000 esi=0x00000000 edi=0x00000000
  Xbox VA of fault: 0xCDCDCDD5
  in sub_001A3F50+0x...
  guest stack (return addresses, innermost first):
    [esp+4   ] 0x001B2C4E
```

Three lines tell you most of the story:

| Line | What it tells you |
|---|---|
| `in sub_001A3F50` | **Where it crashed:** the function at Xbox address `001A3F50` |
| `Xbox VA of fault` | **The address the game tried to use.** Here, nothing is at that address. [[Look Up a Crash Address]] tells you what kind of address it is |
| `Xbox regs` | **What the processor's registers held.** Look for one that is close to the fault address. Here that's `ecx` |

The numbers under `guest stack` show who called this function, the latest first.

**Is the line that starts with `in` missing?** Start the game again. About one report in ten comes without it.

## Step 3: Look at the function

Search the generated code for the function's name. Open a terminal and use the name from your own report:

```powershell
cd C:\recomp\my-game
findstr /s /n /c:"void sub_001A3F50(void)" src\recomp\gen\*.c
```

The answer has the file and the line number:

```text
src\recomp\gen\recomp_0000.c:...:void sub_001A3F50(void)
```

Open that file, go to that line, and read the function from top to bottom. Notepad can do it, but an editor with colours, such as [Visual Studio Code](https://code.visualstudio.com/), makes it a lot nicer. Leave out the bookkeeping, and this one comes down to:

```c
void sub_001A3F50(void)
{
    eax = MEM32(ecx + 8);        /* read a number from the address in ecx, plus 8 */
    eax = eax + 1;
    eax = eax + 1;
    esp += 4; return;            /* go back to the caller, with the answer in eax */
}
```

Now the report makes sense. `ecx` was `0xCDCDCDCD`, and `0xCDCDCDCD` + 8 is `0xCDCDCDD5`, the address in the report. The function expected `ecx` to point at something, and nobody had put a real address in it.

| In the code | What it means |
|---|---|
| `eax`, `ecx`, `edx`, `ebx`, `esi`, `edi` | The processor's registers. `eax` usually holds a function's answer |
| `MEM32(x)`, `MEM16(x)`, `MEM8(x)` | The number stored at Xbox address `x` |
| `PUSH32(esp, x)` | Hand `x` to the next function |
| `sub_00123456()` | Call another function |
| `goto loc_00123456` | Jump to another place in this function |

## Step 4: Choose the smallest fix

| Ask yourself | If the answer is yes |
|---|---|
| Can the game do without this function for now? | **Skip it.** This is the quickest fix, and a good way to see how much further the game gets |
| Is it asking the Xbox's hardware something? | Skip it, and give back the answer that a working Xbox would give |
| Does it need a value that another function should have set? | Find out why that didn't happen. Look at the callers first, then at the functions they call |

It's fine to skip something now and come back later. Write it down in your notes, so you don't forget.

## Step 5: Write the fix

Your own code goes in `src\recomp_manual.c`:

```powershell
notepad src\recomp_manual.c
```

**The first time only:** find the line `extern uint32_t g_eax;` and change it to this:

<!-- edit: ../my-game/src/recomp_manual.c, the line "extern uint32_t g_eax;" -->
```c
#include "recomp/gen/recomp_types.h"
```

This gives your code the same registers that the generated code uses.

Then add your function at the end of the file, with the same name as the one that crashed:

<!-- append: ../my-game/src/recomp_manual.c -->
```c
/* Crashed at the first loading screen: ecx was never set. Skipped for now. */
void sub_001A3F50(void)
{
    g_eax = 0;       /* the answer for the caller */
    g_esp += 4;      /* go back to the caller */
}
```

Two things to get right:

- **Keep the name exactly the same.** `recompile.cmd` sees that you wrote this function yourself, and uses yours instead of the generated one.
- **Copy the number after `g_esp +=`** from the last line of the generated function. It's usually 4. If the last line says `esp += 12; return;`, write `g_esp += 12`. With the wrong number, the game crashes later in a place that has nothing to do with it.

## Step 6: Try it

Double-click `recompile.cmd`, then `play.cmd`.

<!-- run: ../my-game/recompile.cmd -->
<!-- see: Excluding 1 functions defined in -->
<!-- run: ../my-game/play.cmd -->
<!-- see: Game returned. Cleaning up... -->

| What happened | What to do |
|---|---|
| The game got further | Keep the fix, and write it down. The next crash is a new round |
| It crashes in the same function | Your version isn't being used. Check the name, and run `recompile.cmd` again |
| It crashes somewhere else, earlier than before | Check the number after `g_esp +=`. If that's right, the game does need this function |

## When the crash isn't where the problem is

Often the function that crashes is fine, and got a bad value from somewhere else. Follow the trail:

1. **Look at who called it.** Take the first number under `guest stack`. The function with the closest lower address is the caller.
2. **Find where the bad value came from.** In the caller's code, look for the last place where that register was set.
3. **Is it a value from memory**, such as `MEM32(0x004D5370)`? Search the generated code for that address to find the function that should have filled it in. Did that function run? Did you skip it earlier?

**Is a value zero that shouldn't be?** The game doesn't stop at that by itself, because address zero can be read here. Add `set RECOMP_TRAP_NULL=1` to `play.cmd`, and it stops at the exact place where it uses the empty value. Take the line out again when you're done.

## Going deeper

- [What each switch does](https://github.com/sp00nznet/xboxrecomp/blob/v0.19.0/docs/runtime/environment-variables.md): there are switches that watch an address, log every wait, or show each function that was skipped
- [The debugging guide](https://github.com/sp00nznet/xboxrecomp/blob/v0.19.0/docs/pipeline/06-debugging.md): the common causes of a crash, in full detail
- [Ghidra](https://github.com/sp00nznet/xboxrecomp/blob/v0.19.0/tools/ghidra_naming/README.md): a free program that shows the original code, and can put real names on some functions
- [Comparing with an emulator](https://github.com/sp00nznet/xboxrecomp/blob/v0.19.0/docs/technical/xemu-debugging.md): see what the same function does on an emulated Xbox

**Next:** [[Look Up a Crash Address]]

Stuck on one? See [[Ask for Help]].
