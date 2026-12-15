# Common Issues and Fixes

> **Level:** Everyone · **Use:** look up your error · New words? See the [[Glossary]].

**Find your symptom, read the fix.** Sorted by when it happens: setup → pipeline → build → first run → later.

Still stuck? Check [[Debugging]] for the method, or ask in the [Discord](https://discord.gg/CRpzGWZFcu).

## Stuck? Start here

| It failed while… | Go to |
|---|---|
| Installing tools | [1. Setup](#1-setup) |
| Running `py -3 -m tools…` | [2. Pipeline](#2-pipeline-python-steps) |
| Running cmake or compiling | [3. Build](#3-build) |
| Starting the `.exe`: crash or error | [4. First run](#4-first-run-boot) |
| Starting the `.exe`: frozen or black screen | [5. Hangs](#5-hangs-and-black-screens) |
| Playing, after minutes or hours | [6. Later](#6-later-minutes-or-hours-in) |
| I only have a crash address | [7. Crash addresses](#7-crash-address-cheat-sheet) |
| Something *looks* broken but the game runs | [8. False alarms](#8-false-alarms-looks-broken-isnt) |

---

## 1. Setup

| Symptom | Cause | Fix |
|---|---|---|
| `'py' is not recognized` | No Windows Python Launcher (Microsoft Store Python, Linux, macOS) | Use `python` (Store) or `python3` (Linux/macOS) in place of `py -3` |
| `ModuleNotFoundError: capstone` | Capstone not installed | `pip install capstone` |
| `No module named tools` | Running from the wrong folder | Run every `py -3 -m tools.…` command from the **xboxrecomp root** |
| Linux/macOS build can't find SDL2 or epoxy | Build deps missing | Linux: `bash tools/linux/install_deps.sh` · macOS: `bash tools/macos/setup.sh` |
| `bash: buildReleasemy_game.exe: command not found` | Windows path (`\`) typed in Git Bash. `\` is an escape there, so the path became one word. The game never ran | In Bash use `/` and `./`: `cd build/Release && ./my_game.exe 2> stderr.txt`. Or use PowerShell 7 / cmd. See [Which shell](#which-shell-should-i-use) |
| `pytest tools/` shows skips | No C compiler / no 32-bit MSVC on `PATH` | Expected. Tests **skip, not fail** without one. Add clang to `PATH`, or run `py -3 -m tools.conformance` |

### Which shell should I use?

**PowerShell 7 (`pwsh`) or cmd for building and running.** The toolkit is Windows-first (MSVC, `py -3`, Windows paths).

- Best: **Developer PowerShell for VS** (PowerShell 7).
- Avoid **Windows PowerShell 5.1** for saving logs. Its `2>` writes **UTF-16**, and the log tools can't read that. *(General PowerShell behaviour, not from the xboxrecomp docs.)*
- **cmd.exe** saves stderr cleanly too.
- Keep **Git Bash** only for the toolkit's `.sh` scripts (e.g. `tools/ghidra_naming/run_ghidra.sh`).
- PowerShell `$env:` variables last for the whole window. Clear one with `$env:NAME = $null`.

---

## 2. Pipeline (Python steps)

| Symptom | Cause | Fix |
|---|---|---|
| disasm can't find the section layout | Step 2 run without `--json`, or file renamed | Re-run `tools.xbe_parser … --json game_files/default_analysis.json`. Name must be `<xbe name>_analysis.json`, beside the XBE |
| A code section shows `funcs=0` | Library code (movies, middleware) reached only through a table | Name it in `--extra-sections`, or drop `--text-only`. See [library sections](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/pipeline/02-disassembly.md#library-sections-with-no-functions-at-all) |
| Every signature is `cdecl`, 0 params | Skipped `abi_analysis` | Run `py -3 -m tools.abi_analysis game_files/default.xbe -v` before lifting |
| Ghidra names don't show in the C | Names merged **after** lifting | Run `ghidra_naming` + `merge_names.py --apply` **before** `tools.recomp` |
| Lifted code ended up in xboxrecomp | No `--gen-dir` | Re-run `tools.recomp` with `--gen-dir ../mygame/src/recomp/gen` |
| Generated C has `/* mnemonic */` comments | Instruction the lifter doesn't handle yet | Grep for them. Override that function, and report it (see [[Contributing]]) |
| `No module named tools.seed_from_log` (or any `tools.…`) | Ran from your **game** folder | `cd` into the **xboxrecomp clone** first. Pass the log, XBE and JSON files as paths; they can live anywhere |
| `seed_from_log` says `No seedable addresses in the log.` | Log saved as **UTF-16** (Windows PowerShell 5.1 `2>`). The tool reads it with the default encoding, so nothing matches. Also possible: an old, empty log | Check the encoding in Notepad (bottom-right). If `UTF-16 LE`: re-run the game under `pwsh` or cmd, or convert: `Get-Content stderr.txt \| Set-Content -Encoding utf8 stderr_utf8.txt`. Use `--dry-run` first to see the candidates |
| `seed_from_log` finds fewer seeds than failed addresses | It drops addresses that aren't in a code section or don't decode as a function | Expected. Seeding data breaks the build worse than a missing function |
| Compiler killed / out of memory | `--split` too large (one file can hit 250 MB) | Use `--split 250`. On Linux check `dmesg` for the OOM killer |

---

## 3. Build

| Symptom | Cause | Fix |
|---|---|---|
| Got `.lib` files, no `.exe` | Built **xboxrecomp** instead of your game | Build from your **game folder**. xboxrecomp only makes libraries |
| `C1083: Cannot open include file: 'recomp_types.h'` | Lifting (step 7) didn't finish | Re-run `tools.recomp`; look for the `wrote …/recomp_types.h` line |
| `MSB1008: Only one project can be specified` | Git Bash turned `/m` into `M:/` | Use `cmake --build build --parallel`, or set `MSYS_NO_PATHCONV=1` |
| `C2065: 'dr2': undeclared identifier` (or `cr0`) | Data was disassembled as code | Stub that address in `recomp_manual.c`. See [privileged registers](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/pipeline/04-lifting.md#privileged-registers) |
| `LNK2001: unresolved external symbol recomp_abi_violation_log` | `RECOMP_ABI_CHECK` set only on your target | Use `add_compile_definitions(RECOMP_ABI_CHECK=1)` **before** `add_subdirectory`. See [both halves](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/pipeline/05-runtime.md#recomp_abi_check-needs-both-halves) |
| `warning C4717: recursive on all control paths` | A no-return call swallowed the next function (often the CRT thread start) | Seed the swallowed function and re-run disasm. See [no-return call](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/pipeline/02-disassembly.md#a-no-return-call-swallows-the-next-function) |
| Only `.obj` files in a `*.dir` folder (e.g. `xbox_kernel.dir`) | That's CMake/MSBuild's temp build folder: one `.obj` per `.c`, later packed into a `.lib` | **Normal.** Source is still in `src/`. Edit there. The `.dir` folder can be deleted; the next build remakes it |
| Build very slow / huge objects | Normal: millions of lines of C | Use Release. Template already sets `/bigobj` |

---

## 4. First run (boot)

| Symptom | Cause | Fix |
|---|---|---|
| Double-click the `.exe`: busy cursor, then **nothing**, no window | No window by default (the template only boots). And a double-click throws stderr away, so crashes are invisible | Run from a terminal in the `.exe`'s folder, with a window and a log: see [first run command](#first-run-command) |
| **Exits cleanly after two kernel calls** | Thread start routine has no dispatch entry. Most common "built and did nothing" | `py -3 -m tools.seed_from_log run.log game/default.xbe --functions … --seeds …`, re-run disasm with `--seed-functions`, lift again |
| `[ICALL] Failed to resolve VA 0x…` **between** functions | Function reached only through a pointer (callback, vtable, thread) | Seed it. Confirm in Ghidra first. See [pointer-only](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/pipeline/02-disassembly.md#reached-only-through-a-pointer) |
| Many `[ICALL] Failed to resolve VA` in **library sections** (`DSOUND`, `D3D`, `XPP`, `XONLINE`…), then a crash | Disasm ran with `--text-only`, which skips every library section. The skipped init calls leave garbage pointers, so the crash is a *side effect* *(likely cause, inferred)* | Match each VA to the section table at the top of stderr. Re-run disasm **without** `--text-only`, then do the [ICALL fix loop](Debugging#the-icall-fix-loop). Don't debug the crash until the ICALLs are gone |
| `[ICALL] Failed to resolve VA` **inside** a function | Two functions merged, or a jump table the lifter missed (`memcpy`/`memmove`) | See [merged](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/pipeline/02-disassembly.md#back-to-back-functions-merged) and [missed tables](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/pipeline/04-lifting.md#tables-the-pattern-match-misses) |
| `[KERNEL] Unimplemented ordinal N` | Kernel function not built yet | Implement it in `src/kernel/`, register in `kernel_thunks.c`. See [[Contributing]] |
| Can't find game files / `Failed to load default.xbe` | The template opens the XBE relative to the **current folder**, not the `.exe` (plain `fopen`). A double-click happens to set it to the `.exe` folder; a terminal may not | `cd` into the `.exe`'s folder before running. From Git Bash use `cd E:/game`, not `cd /e/game` |
| `RECOMP_MISSING_FILES` lists files | Game asked for files that aren't there | Copy the full extracted disc, not only `default.xbe` |
| Crash at `0x00000000` | A global pointer never got set (init was stubbed or failed) | Trace back to the function that should set it. Fix that, not the reader |
| Crash at `0xFD……` | GPU (NV2A) register access | Make sure the crash handler is installed before any lifted code runs |
| Crash at `0xFE……` | Audio (APU) register access | Init the APU and MMIO hooks; try `RECOMP_AC97_READY=1` |
| `SKIP-READ` in stderr | Read from unmapped memory | Check mirror views. Often a host pointer used as an Xbox address |
| Override in `recomp_manual.c` is ignored | You wrapped it (`sub_X_gen`) | **Replace** it: define `sub_X` itself. See [replace, don't wrap](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/pipeline/05-runtime.md#replace-dont-wrap) |
| Override's return value "doesn't stick" | Hand-written `extern uint32_t g_eax;` (wrong variable) | `#include "recomp_types.h"` and delete your own `extern`s |
| CRT duplicates `NtCurrentThread()` forever | Negative pseudo-handle widened wrong | Fixed in current toolkit. Update your submodule. See [pseudo-handles](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/technical/kernel-replacement.md#pseudo-handles-are-negative) |

### First run command

Run from the `.exe`'s folder, with a window, a watchdog and a saved log. The `.exe` is named after `project()` in your game's CMakeLists.

**PowerShell 7 / Developer PowerShell:**
```powershell
cd build\Release
$env:RECOMP_FB_WINDOW = "1"
$env:RECOMP_WATCHDOG_SECS = "10"
.\my_game.exe 2> stderr.txt
```

**Git Bash:**
```bash
cd build/Release
RECOMP_FB_WINDOW=1 RECOMP_WATCHDOG_SECS=10 ./my_game.exe 2> stderr.txt
```

---

## 5. Hangs and black screens

| Symptom | Cause | Fix |
|---|---|---|
| Window frozen, CPU at 100% | Spin-wait on a GPU register that's always 0 | Find the wait with `RECOMP_WATCHDOG_SECS=10`; stub it in `recomp_manual.c` |
| **Runs, never draws a frame** | A startup probe failed (often audio) and the game skipped its whole init | Try `RECOMP_AC97_READY=1`. Then `RECOMP_NV2A_TRACE=1`, `RECOMP_PB_EXEC=1`. See [never draws](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/pipeline/06-debugging.md#runs-never-draws-a-frame) |
| Thread stuck waiting | A wait that never returns | `RECOMP_WAIT_LOG=1` names the handle. Find what should signal it |
| `Present` never returns (D3D8 3925) | Flip uses a software interrupt | `RECOMP_PGRAPH_TRAP=1` (Windows) |
| Waits at boot for network | Fake cable "plugged in", no network card | `RECOMP_ETH_LINK=0` |
| Stall far from the cause | Code hit an unresolved stub | `RECOMP_STUB_LOG=1` shows each stub the first time it runs |

> A shim that just makes a wait return usually **moves** the stall. Find the probe that failed.

---

## 6. Later (minutes or hours in)

| Symptom | Cause | Fix |
|---|---|---|
| Slows to ~1 FPS after a few minutes | Old 32-bit call counter wrapped, logging every call | Fixed in current toolkit. Update. See [counters](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/technical/kernel-replacement.md#counters-outlive-32-bits) |
| Out of memory as heap grows | Wrong error code stopped the CRT heap growing | Fixed in current toolkit. See [heap 487](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/technical/kernel-replacement.md#the-heap-grows-only-on-487) |
| Crash after 30+ minutes | Stack leak from failed ICALLs | Fix the failing ICALLs. Use `RECOMP_ICALL_SAFE` for stdcall call sites. Watch `g_esp` |
| Stack overflow | Recursive indirect calls burn the **native** stack | Raise native stack size in linker, or stub one function in the loop |
| File names / strings turn to garbage | Game writes into `.rdata` | Read those strings from the original XBE copy. See [.rdata](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/technical/memory-layout.md#rdata-string-corruption) |
| Wrong results after a divide by zero | A crash handler swallowed it before the game's own `__except` | Never catch divide-by-zero in the crash handler. See [division by zero](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/pipeline/06-debugging.md#division-by-zero) |

---

## 7. Crash address cheat sheet

| Crash address | Likely cause |
|---|---|
| `0x00000000`–`0x0000FFFF` | NULL pointer |
| `0x00010000`–`0x00780000` | Xbox code/data; uninitialized global |
| `0x00780000`–`0x00F80000` | Stack corruption or overflow |
| `0x00F80000`–`0x04000000` | Heap; failed or stale allocation |
| `0x76XXXXXX` | Mirror view that Windows wouldn't map |
| `0x80000000`+ | Code expects kernel memory |
| `0xFD000000`+ | NV2A GPU registers |
| `0xCDCDCDCD` | Uninitialized heap (MSVC debug fill) |
| `0xDDDDDDDD` | Freed heap (MSVC debug fill) |
| Garbage like `0x1C45BA68` as a call target | Corrupted vtable |

Source: [06-debugging.md](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/pipeline/06-debugging.md#memory-access-violations).

---

## 8. False alarms (looks broken, isn't)

| You see | Why it's fine | Real problem looks like |
|---|---|---|
| `xbox_kernel.log` starts with dozens of `Unresolved kernel ordinal N`, mostly **ordinal 0**, and `Thunk table: X/378 resolved` | That log comes from an **older native table** (`xbox_resolve_ordinal()` in `kernel_thunks.c`). Game code doesn't use it. Its init loop runs all 378 slots, past your game's real import count, so empty slots read as "ordinal 0". A few real ordinals can show too, because the bridge covers them instead | Check **stderr** for `Kernel thunk bridge: N/N resolved`. A truly missing function prints `[KERNEL] WARNING: no bridge for ordinal N (slot S), returning 0` |
| `t:\$u\contentmeta.xbx` not found | No save data on a first run | Only matters if it repeats after a save |
| `NtFsControlFile(0x90020) - stub` returning `0xC00000BB` | `0x90020` is FSCTL_DISMOUNT_VOLUME, sent while the game formats its cache partition | Only matters if boot stops right there |

Game code reaches the kernel through the **bridge** (`src/kernel/kernel_bridge.c`, synthetic addresses at `0xFE000000 + slot*4`). See [kernel-replacement.md](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/technical/kernel-replacement.md).
