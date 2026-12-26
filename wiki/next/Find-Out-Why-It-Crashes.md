# Find Out Why It Crashes

> **Level:** Intermediate · **Time:** 30 min for your first fix

**A crash report names the function that went wrong. You look at what that function was doing, and give the game a way past it.** Every port is built out of small fixes like this one.

You need to read a little C for this page. You don't need to understand the whole game, only one small function at a time.

## Step 1: Make a quick recompile script

`start.py` tries out every switch each time, and that takes a while. While you fix crashes, you want to be faster. This script only recompiles and builds. It also keeps small functions apart, so that a crash report names exactly the right one.

```powershell
cd C:\recomp\my-game
notepad recompile.cmd
```

Paste this in and save:

<!-- file: ../my-game/recompile.cmd -->
```bat
@echo off
rem Recompiles your game after you changed something. start.py also looks for switches; this doesn't.
rem Keep this file in your game's folder.
set "GAME=%~dp0"
set "SDK=%GAME%xboxrecomp"
if not exist "%SDK%\tools" set "SDK=%GAME%..\xboxrecomp"
set "XBE=%GAME%game\default.xbe"
set "SEEDS=%GAME%config\seed_functions.json"
cd /d "%SDK%" || goto stopped
if not exist "%GAME%config" mkdir "%GAME%config"
if not exist "%SEEDS%" echo []> "%SEEDS%"
set "EXTRA="
findstr /b "RECOMP_GUEST_LOCK=1" "%GAME%recomp.env" >nul && set "EXTRA=--back-edge-yield"

echo.
echo === 1 of 4: Read the game file, and add functions that the last run missed
py -3 -m tools.xbe_parser "%XBE%" --json "%GAME%game\default_analysis.json" || goto stopped
if exist "%GAME%log.txt" if exist tools\disasm\output\functions.json (
  py -3 -m tools.seed_from_log "%GAME%log.txt" "%XBE%" --functions tools\disasm\output\functions.json --seeds "%SEEDS%" || goto stopped
)

echo.
echo === 2 of 4: Find the functions
py -3 -m tools.disasm "%XBE%" --seed-functions "%SEEDS%" -v || goto stopped
py -3 -m tools.func_id "%XBE%" -v || goto stopped
py -3 -m tools.abi_analysis "%XBE%" -v || goto stopped

echo.
echo === 3 of 4: Translate to C
py -3 -m tools.recomp "%XBE%" --all --split 250 --split-functions 1000 --exclude-manual "%GAME%src\recomp_manual.c" --gen-dir "%GAME%src\recomp\gen" %EXTRA% || goto stopped

echo.
echo === 4 of 4: Build
rem /Ob1 keeps every function of the game apart, so a crash report names the right one.
cmake -S "%GAME%." -B "%GAME%build" -DCMAKE_C_FLAGS_RELEASE="/O2 /Ob1 /DNDEBUG" || goto stopped
py -3 -m tools.build_watch "%GAME%." || goto stopped

echo.
echo Done. Now run play.cmd.
pause
exit /b 0

:stopped
echo.
echo It stopped here. The lines above say why.
pause
exit /b 1
```

<details>
<summary>On Linux and macOS</summary>

Make `recompile.sh` instead, and run it with `bash recompile.sh`:

```bash
#!/bin/bash
# Recompiles your game after you changed something. start.py also looks for switches; this doesn't.
set -e
game="$(cd "$(dirname "$0")" && pwd)"
xbe="$game/game/default.xbe"
seeds="$game/config/seed_functions.json"
sdk="$game/xboxrecomp"
[ -d "$sdk/tools" ] || sdk="$game/../xboxrecomp"
cd "$sdk"
[ -f .venv/bin/activate ] && source .venv/bin/activate
mkdir -p "$game/config"
[ -f "$seeds" ] || echo "[]" > "$seeds"
extra=""
grep -q "^RECOMP_GUEST_LOCK=1" "$game/recomp.env" && extra="--back-edge-yield"

python3 -m tools.xbe_parser "$xbe" --json "$game/game/default_analysis.json"
if [ -f "$game/log.txt" ] && [ -f tools/disasm/output/functions.json ]; then
  python3 -m tools.seed_from_log "$game/log.txt" "$xbe" --functions tools/disasm/output/functions.json --seeds "$seeds"
fi
python3 -m tools.disasm "$xbe" --seed-functions "$seeds" -v
python3 -m tools.func_id "$xbe" -v
python3 -m tools.abi_analysis "$xbe" -v
python3 -m tools.recomp "$xbe" --all --split 250 --split-functions 1000 --exclude-manual "$game/src/recomp_manual.c" --gen-dir "$game/src/recomp/gen" $extra
cmake -S "$game" -B "$game/build" -DCMAKE_C_FLAGS_RELEASE="-O2 -fno-inline-functions -DNDEBUG"
python3 -m tools.build_watch "$game"
echo "Done. Now run play.sh."
```

</details>

Double-click **recompile.cmd**, then **play.cmd**. The first time, it builds everything again. After that, it only builds what changed.

<!-- run: ../my-game/recompile.cmd -->
<!-- see: Done. Now run play.cmd. -->
<!-- run: ../my-game/play.cmd -->

**While you fix crashes, use `recompile.cmd`.** `start.py` uses your fixes too, but it tries out every switch again. Run it again when your game gets a lot further: it may need other switches by then.

## Step 2: Read the crash report

The report is at the end of `log.txt`, and it starts with `[CRASH]`. If you also see `Failed to resolve VA` in the log, run `recompile.cmd` and `play.cmd` once more first: a function that was missing is often the reason for the crash that follows.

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

**Does the `in` line name the program, such as `my_game_recomp.exe+0x1F1B`?** Then Windows couldn't find the function's name this time. Start the game again.

**Does it say `Divide by zero (or overflow)` instead of `Access violation`?** Then there is no fault address. Look in the function for a `/` or a `%`, and find out why the number after it is zero.

**Does it say `Stack overflow`?** Then functions kept calling each other, or themselves, until there was no room left. `Native stack`, at the end of the report, shows which ones: the same names come back again and again. Is one of them yours? Then look for the place where it calls its own name.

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

Add your function at the end of the file, with the same name as the one that crashed:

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

- **Keep the name exactly the same.** The tools see that you wrote this function yourself, and use yours instead of the generated one.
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

**Is a value zero that shouldn't be?** The game doesn't stop at that by itself, because address zero can be read here. Turn on `RECOMP_TRAP_NULL=1` in `recomp.env`, and it stops at the exact place where it uses the empty value. Turn it off again when you're done.

## Going deeper

- [What each switch does](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/runtime/environment-variables.md): there are switches that watch an address, log every wait, or show each function that was skipped
- [The debugging guide](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/pipeline/06-debugging.md): the common causes of a crash, in full detail
- [Ghidra](https://github.com/BearddOddity/xboxrecomp/blob/contribution/tools/ghidra_naming/README.md): a free program that shows the original code, and can put real names on some functions
- [Comparing with an emulator](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/xemu-debugging.md): see what the same function does on an emulated Xbox

**Next:** [[Look Up a Crash Address]]

Stuck on one? See [[Ask for Help]].
