# Environment Variables

> Every `RECOMP_*` switch the runtime and tools read, what it does, and what it defaults to.
>
> **Read this when:** a title needs a bring-up switch, a log is asking you to set one, or you want to know what a variable you found in a script does.
>
> Part of the [Documentation Index](../INDEX.md)

Almost everything here is **off by default**. A switch that changes behaviour is a per-title opt-in: set it for the title that needs it and leave it unset for the rest, so one title's fix never moves another's output. Debug switches only print or dump; they never change what the title does.

How to read the tables:

- **Default** is what happens with the variable unset. "off" means it stays off until you set it, and "on" means it is active until you set `0`.
- **To turn a switch on, set it to `1`. To turn it off, set it to `0` or remove it.** Two still count as on at `0`, so remove those instead: `RECOMP_INPUT_DIAG` and `RECOMP_WIN_PLACEHOLDER`.
- **Where** is the source file that reads it, so the code is one search away.
- Values are text. A variable that takes an address, a path or a number is "set" when it exists; to turn that one off, remove it.

## Set them once per game: recomp.env

A game repo keeps the switches its title needs in `recomp.env`, one `KEY=VALUE` per line, so nobody sets them in the shell by hand. The exe applies the file first thing at start (`recomp_env_load()`, `src/kernel/recomp_env.c`) and prints one `[ENV]` line per switch, so every log shows what was on.

- **Make one:** `py -3 -m tools.env_table ../my_game/recomp.env` from the toolkit root. It lists every switch on this page, commented out, except `RECOMP_FB_WINDOW=1`. `tools.new_game` writes it for a new project.
- **Turn a switch on:** remove the `#`. Replace placeholders (`<va>`, `N`, `1..8`, `a|b`) with a real value; a line still holding one is skipped with a warning.
- **Which file:** `recomp.env` beside the `.exe` first, then the game folder's copy (the template bakes its path in), or any file named by `RECOMP_ENV_FILE`.
- **Shell wins:** a variable already set in the shell is kept, so one run can still try something without editing the file.
- **Find what a title needs:** `py -3 -m tools.env_probe build/Release/my_game.exe` (run from where you run the game) tries the documented boot fixers one by one (plus a few GPU bundles whose switches only help together, and `RECOMP_D3D_DEVICE` with the address `tools.d3d_wait` reads from `game/default.xbe`), keeps each that gets the title clearly further (longer alive, more files opened, more of the last frame lit, more frames, more threads; a gain under 10%, within run-to-run noise, or of only one or two frames does not count), tries the switches again on top of a later pick that opened a gate (a title that quits at a media check shows nothing for anything tried before the switch that gets it past), tries the rest on top of a switch that crashed only after getting further (past its GPU wait a title goes on to start DirectSound, which needs `RECOMP_AC97_READY`), drops any pick the title does just as well without (and an earlier pick of a switch a later pick sets to another value, such as `RECOMP_VBLANK=1` once `=paced` is kept), and with `--lock` writes the rest into `recomp.env`. A switch the exe does not read (built from an older runtime) is skipped. Every run's log, and its last frame (with `RECOMP_PB_EXEC`), stays in `env_probe/`; `best_frame.bmp` comes from one last run with every pick, 150 s long (`--final-secs`), also when no new switch helped (a later `tools.first_boot` round has the earlier picks on in `recomp.env` already), to see whether the title reached its title screen even when that comes after a long intro. A title that loads for minutes needs `--final-secs 300` (one reached its title at about 150 s); `tools.first_boot` passes its own `--final-secs` through when given. Some stalls come only after a title has drawn for a while, past where a `--secs` run ends: when that last run's frames stop (its last two `[GPU]` reports show the same flip count, `FROZE` in the output), the switches made for such a stall (`RECOMP_D3D_CAUGHT_UP_FILL`, `RECOMP_GUEST_LOCK`, `RECOMP_GUEST_CPUS=one`, `RECOMP_PVIDEO`, `RECOMP_VBLANK=paced`, the ones not already picked) get runs as long as that one: all together, then each left out once (one the title does just as well without is dropped; a pick there replaces an earlier pick of the same switch, such as `RECOMP_VBLANK=paced` over `=1`); when all together do not help, each left out of the whole set once (one of them may break the rest), then one at a time. A run counts as past the stall when frames still come over its last 30 s, not by its frame total (a title can flip fast on a loading screen before it freezes), its last frame is not black, and it opened no clearly fewer files and started no clearly fewer threads; how long the frozen run lived is not compared, as one that froze can end on its own early. One title froze about 95 s in, as its front-end movie opened, which a 90 s run never saw. Test input in the shell (`RECOMP_PAD_SCRIPT`, `RECOMP_PAD_LIVE`) reaches every run; when its first press comes after the first half of a `--secs` run, the same long runs come also when the last run did not freeze, over those switches and `RECOMP_USB` (a title's pad is a USB device, so without it a scripted press never arrives), and a run counts there when it opens clearly more files than the last run (it got past the title screen into a race or level). Last comes speed, in runs as long again, judged by frames a second (the middle `[GPU]` report of each run's second half; the probe prints it, and the fastest report after the first, with each run): a title flipping more than 62 a second anywhere in the run (a menu, a loading screen) is ahead of the vblank its swap interval waits for, so `RECOMP_FLIP_PACING=1` is tried and kept when it takes hold (its `[GPU] flip hold` lines show held flips and the rate settles within 62; it needs `RECOMP_VBLANK=paced`); then `RECOMP_GPU_BACKEND=d3d11` (an exe that does not read it, as on a POSIX build, skips it) is kept when the frame rate is clearly higher (by 10% and 2) with the same checks. A back end that runs ahead of the vblank is judged paced; when nothing can pace it, or pacing holds nothing, it is not kept, so a fresh build never plays faster than the console. Neither shows in a `--secs` run, and the rate counts only what the final run reaches: a test input that gets the title into play makes it count.

The file belongs to the game, never to the toolkit: what one title needs stays in that title's repo.

| Variable | Default | What it does | Where |
|---|---|---|---|
| `RECOMP_ENV_FILE=<path>` | `recomp.env` beside the `.exe` | Reads the switches from this file instead. Set it in the shell: inside a switch file it has no effect. | `recomp_env.c` |

## Set them once per game: recomp.env

A game repo keeps the switches its title needs in `recomp.env`, one `KEY=VALUE` per line, so nobody sets them in the shell by hand. The exe applies the file first thing at start (`recomp_env_load()`, `src/kernel/recomp_env.c`) and prints one `[ENV]` line per switch, so every log shows what was on.

- **Make one:** `py -3 -m tools.env_table ../my_game/recomp.env` from the toolkit root. It lists every switch on this page, commented out, except `RECOMP_FB_WINDOW=1`. `tools.new_game` writes it for a new project.
- **Turn a switch on:** remove the `#`. Replace placeholders (`<va>`, `N`, `1..8`, `a|b`) with a real value; a line still holding one is skipped with a warning.
- **Which file:** `recomp.env` beside the `.exe` first, then the game folder's copy (the template bakes its path in), or any file named by `RECOMP_ENV_FILE`.
- **Shell wins:** a variable already set in the shell is kept, so one run can still try something without editing the file.
- **Find what a title needs:** let `tools.env_probe` try the switches for you, as described next.

### Let env_probe find the switches

Run it from the folder you run the game from (the one holding `game/`):

```
py -3 xboxrecomp/tools/env_probe.py build/Release/my_game.exe --lock
```

`xboxrecomp/` is the toolkit's folder; write its real path if it is somewhere else. `-m tools.env_probe` is found only from inside the toolkit.

1. It runs the game as it is, then once more per switch: the documented boot fixers one by one, plus a few GPU bundles whose switches only help together. A switch the exe does not read (built from an older runtime) is skipped.
2. It keeps each switch that gets the title clearly further: longer alive, more files opened, more of the last frame lit, more frames, more threads. A gain under 10%, within run-to-run noise, or of only one or two frames does not count.
3. It tries the switches again on top of a later pick that opened a gate. A title that quits at an early check shows nothing for anything tried before the switch that gets it past.
4. It tries the rest on top of a switch that crashed only after getting further.
5. It drops any pick the title does just as well without, and an earlier pick of a switch that a later pick sets to another value (`RECOMP_VBLANK=1` once `=paced` is kept).
6. It makes one last run with every pick, 150 s long, also when no new switch helped. With `--lock` it writes the picks into `recomp.env`.

**What to look at:** `env_probe/best_frame.bmp` (with `RECOMP_PB_EXEC`) is the last frame of that last run. It shows whether the title reached its title screen, even when that comes after a long intro. Every run's log and last frame are in `env_probe/` too.

**A title that loads for minutes** needs `--final-secs 300`. One reached its title at about 150 s.

#### When the picture freezes late

Some stalls come only after a title has drawn for a while, past where a `--secs` run ends. One title froze about 95 s in, as its front-end movie opened, which a 90 s run never saw. `env_probe` prints `FROZE` when the last run's frames stop (its last two `[GPU]` reports show the same flip count), and then does this on its own:

1. It takes the switches made for such a stall that are not already picked: `RECOMP_GUEST_LOCK`, `RECOMP_GUEST_CPUS=one`, `RECOMP_VBLANK=paced`. Their runs are as long as the last run.
2. It tries them all together, then leaves each out once and drops one the title does just as well without. A pick here replaces an earlier pick of the same switch, such as `RECOMP_VBLANK=paced` over `=1`.
3. When all together do not help, it leaves each out of the whole set once (one of them may break the rest), then tries them one at a time.

A run counts as past the stall when all of these hold:

- Frames still come over its last 30 s. The frame total is not used, because a title can flip fast on a loading screen before it freezes.
- Its last frame is not black.
- It opened no clearly fewer files and started no clearly fewer threads. How long the frozen run lived is not compared, because a run that froze can end on its own early.

#### With test input

Test input in the shell (`RECOMP_PAD_SCRIPT`, `RECOMP_PAD_LIVE`) reaches every run. When its first press comes after the first half of a `--secs` run, the same long runs come also when the last run did not freeze, over those switches and `RECOMP_USB` (a title's pad is a USB device, so without it a scripted press never arrives). A run counts there when it opens clearly more files than the last run: it got past the title screen into a race or level.

### Where the file belongs

The file belongs to the game, never to the toolkit: what one title needs stays in that title's repo.

| Variable | Default | What it does | Where |
|---|---|---|---|
| `RECOMP_ENV_FILE=<path>` | `recomp.env` beside the `.exe` | Reads the switches from this file instead. Set it in the shell: inside a switch file it has no effect. | `recomp_env.c` |

## Bring-up and diagnostics

Start here when a title does not run. See [Step 6: Iterative Debugging](../pipeline/06-debugging.md) for the workflow these belong to.

| Variable | Default | What it does | Where |
|---|---|---|---|
| `RECOMP_WATCHDOG_SECS=N` | off | Dumps registers, PUT/GET, the main thread's guest stack and every live spawned guest thread's stack (`[THREAD]` lines) when the title stops making progress for N seconds. | `xbox_memory_layout.c`, `kernel_bridge.c` |
| `RECOMP_WATCH=<va>` | off | Names the guest code that writes a value at an address (a callback slot, a "ready" flag). Wrap the address in `[` `]` to watch the word it points to. | `xbox_memory_layout.c` |
| `RECOMP_WATCH_LEN` | off | Length in bytes of the watched range. | `xbox_memory_layout.c` |
| `RECOMP_WAIT_LOG=1` | off | One `[WAIT]` line for each single-object wait that timed out or lasted 500 ms or more. With `RECOMP_WATCHDOG_SECS`, the watchdog also lists every wait still in progress (`[WAIT] still blocked`), which is the only way to see a thread blocked forever. | `kernel_sync.c` |
| `RECOMP_WATCH_DEPTH` | 14 | Frames printed per watch hit; identical consecutive return addresses are folded. | `xbox_memory_layout.c` |
| `RECOMP_WATCH_RAW` | off | Also prints the raw stack frame, to see which object the writer was working on. | `xbox_memory_layout.c` |
| `RECOMP_KERNEL_WATCH=<va>` | off | Reports a guest address whenever a kernel bridge call changes it. | `kernel_bridge.c` |
| `RECOMP_KERNEL_WATCH_ALL` | off | With the above: prints every sample, so a value that was already wrong at the first call shows. | `kernel_bridge.c` |
| `RECOMP_KERNEL_LOG_BUDGET=N` | 200 | Number of kernel-call log lines kept before the log goes quiet. | `kernel_bridge.c` |
| `RECOMP_KERNEL_UNIMPL_FAIL=1` | off | Kernel calls nothing implements fail with `STATUS_NOT_IMPLEMENTED` instead of answering 0 (success). The log names each one either way. | `kernel_bridge.c` |
| `RECOMP_IRQL_TRACE` | off | Prints the first IRQL transitions; a lower from a level the raise did not set is a calling-convention bug. | `kernel_hal.c` |
| `RECOMP_UNIMPL_TRAP=1` | off | Stops at the first untranslated instruction that is actually reached, instead of logging it. | `templates/new-game/src/recomp_manual.c` |
| `RECOMP_STUB_LOG=1` | off | Prints each unresolved stub the first time it runs, with return address and `esp`. Read by the generated stubs file. | `tools/recomp/translator.py` |
| `RECOMP_TRACE_BUDGET=N` | 400000 | Lines of the call trace kept; a larger file is better than a hole. | `recomp_trace.c` |
| `RECOMP_TRACE_PROFILE=N` | 20000000 | Prints the call profile every N calls (and at exit). | `recomp_trace.c` |
| `RECOMP_TRACE_ARGS=N` | off | Adds N stack arguments to each trace line. | `recomp_trace.c` |
| `RECOMP_TRACE_DEREF` | off | Follows pointer arguments one level in the trace. | `recomp_trace.c` |
| `RECOMP_CS_TRACE_CRT[=all]` | off | Traces critical-section activity (CRT sections only, or all). | `kernel_rtl.c` |
| `RECOMP_CS_WATCH=<va>` | off | Traces one critical section by address. | `kernel_rtl.c` |
| `RECOMP_POKE=va[:val][,...]` | off | Holds guest globals at a value. A bring-up probe, not a fix. | `xbox_memory_layout.c` |
| `RECOMP_PEEK=<va>[,...]` | off | Prints guest words at each report, both as a number and as a pointer. Reads RAM and contiguous memory (`0x80000000` up), where GPU semaphores and pushbuffers live. | `nv2a_pb_exec.c` |
| `RECOMP_PEEK_CHAIN` | off | Follows a pointer chain level by level and says where a null breaks it. | `nv2a_pb_exec.c` |
| `RECOMP_TRAP_NULL` | off | Protects the null page so a null dereference faults. | `xbox_memory_layout.c` |
| `RECOMP_FORCE_RETURN` | off | Turns on the early return of functions generated with `--force-return`; without it they behave normally. | `xbox_memory_layout.c` |
| `RECOMP_MISSING_FILES` | list | `0` turns the missing-file report off, `all` lists every miss, otherwise the default report. | `kernel_missing.c` |
| `RECOMP_MISSING_FILES_LIST=<path>` | off | Writes the missing-file list to that path on exit. | `kernel_missing.c` |
| `RECOMP_SKIP_MOVIES=1` | off | Reports `.xmv`, `.bik`, `.sfd` and `.wmv` files as not found, so a title skips an intro movie that stalls on a black screen. A value starting with `.` lists the extensions instead (`.xmv,.bik`). Bring-up only: the movies are the title's own output, and a title whose menu is itself a movie needs it off. `hold` is for playing instead: movies play, and holding A on the first pad for 1 s ends the one playing (its file reads return end of file, as at a movie's end). A is read as the title reads it, so under `RECOMP_USB=1` presses from `RECOMP_PAD_SCRIPT` count too. The A press that started the movie does not count until it is let go. Only a movie that is the show ends: with `RECOMP_PB_EXEC` on, a hold during which the picture changes (the frames' draw counts spread by more than 4 plus a quarter, or their vertex counts by more than 4 plus 1/32, as a menu over a background movie redraws when A selects something: another screen, other text) is dropped, and the movie plays on; A has to be let go and held again. Without the executor there are no frames to look at, and such a menu loses its background movie as before. Once A has been held a third of the hold (50-500 ms) and, with the executor drawing, two frames have finished since the press without the picture changing, the framebuffer window shows "HOLD A TO SKIP" with a bar that fills over the hold (so a tap, or a press a menu answers, shows nothing), then "MOVIE SKIPPED" (drawn on the window's copy of the frame only, never in guest memory or `RECOMP_FB_DUMP` files). `hold:<ms>` sets the hold (100-60000 ms). Logs `[FILE] RECOMP_SKIP_MOVIES=hold: <file> plays`, `... <file> ends here (over <n> frames: <lo>-<hi> draws, <lo>-<hi> vertices a frame)` and `... the picture changed while A was held (over <n> frames: <lo>-<hi> draws, <lo>-<hi> vertices a frame), so <file> plays on`. | `kernel_bridge.c`, `movie_skip.h`, `usb_gamepad.c`, `osd.c` |
| `RECOMP_CMDLINE=<text>` | off | Command line handed to the title, as a launcher would (`+map intro`). | `kernel_bridge.c` |
| `RECOMP_GAME_DIR=<dir>` | off | The extracted game folder for a `templates/new-game` exe; loads `default.xbe` from it. Wins over `YOUR_GAME_DIR`, so the exe runs from its build folder. | `templates/new-game/src/main.c` |

## Memory and kernel

Opt-ins that change how the kernel layer behaves. Each fixes a class of titles; none is a default. See [Xbox Kernel Replacement](../technical/kernel-replacement.md) and [Memory Layout Reproduction](../technical/memory-layout.md).

| Variable | Default | What it does | Where |
|---|---|---|---|
| `RECOMP_SAVE_DIR=<dir>` | off | Root for the title's `UDATA`, `TDATA` and cache folders; created if missing. Absolute. Saves left in the game folder are then not used. | `kernel_path.c` |
| `RECOMP_HEAP_RECLAIM` | off | Gives freed guest heap back. | `xbox_memory_layout.c` |
| `RECOMP_HEAP_SPLIT=0` | on | Hands a freed heap block over whole on reuse instead of splitting one with 64 KB or more to spare. | `xbox_memory_layout.c` |
| `RECOMP_PHYS_RAM_ALIAS=0` | on | `MmGetPhysicalAddress` names a heap page below 64 MB by its own address again, instead of its alias in the first RAM mirror. | `xbox_memory_layout.c` |
| `RECOMP_EXT_VMA` | off | Extended virtual-memory areas above the mirrors. | `guest_vmem.c`, `xbox_memory_layout.c` |
| `RECOMP_CONTIG_AVOID_IMAGE=1` | off | Keeps contiguous allocations out of the image range. | `xbox_memory_layout.c` |
| `RECOMP_WIN_PLACEHOLDER` | off | Reserves the guest window with placeholders on Windows hosts where fixed bases are taken. | `xbox_memory_layout.c` |
| `RECOMP_TITLE_KEVENTS=1` | off | Host events for events a title builds inline instead of through `KeInitializeEvent`. | `kernel_bridge.c` |
| `RECOMP_GUEST_LOCK=1` | off | Only one guest thread runs guest code at a time. Every 600 vblanks a `[GUEST] cpu` line counts turns, kernel calls and waits, and ends `free N of M ms`: how long no guest code ran. Little free time with frames short of the title's rate means the title's own code is the limit. | `kernel_guest_cpu.c` |
| `RECOMP_GUEST_QUANTUM=ms` | 4 | With the lock: milliseconds before the lock is handed over (0 = at every call). | `kernel_guest_cpu.c` |
| `RECOMP_GUEST_CPU_TRACE[=ms]` | off | With the lock: periodic trace of who holds it. | `kernel_guest_cpu.c` |
| `RECOMP_GUEST_CPUS` | all | `all`, a core number, or `one`: pin the title's threads to one core. `one` (or any word but `all`) picks the lowest core the process may use. So does a number of a core the process may not use. | `kernel_thread.c` |
| `RECOMP_CS_MODE=single` | per-section | Backs every critical section with one host lock. | `kernel_rtl.c` |
| `RECOMP_CS_MODE=guest` | per-section | Runs critical sections on the guest's own structure (state at +0x10), falling back to the shadow for ones that don't read as critical sections. | `kernel_rtl.c` |
| `RECOMP_WORKERS` | off | Runs requests of the title's worker threads inline. A bisecting tool for concurrency bugs. | `kernel_bridge.c` |
| `RECOMP_IO_APC_DEFER=1` | off | Runs a read's completion routine at the issuing thread's next alertable wait, as the hardware does, instead of inside the read. For a title that marks a request busy after issuing it and waits for the routine to clear it. The same as calling `xbox_SetDeferredIoApc(1)`. | `kernel_bridge.c` |
| `RECOMP_ASYNC_IO` | off | Reports a read on an asynchronous handle as still in flight. The data is read synchronously either way. | `kernel_bridge.c` |
| `RECOMP_DISPATCH_GATE=1` | off | The one-CPU gate: guest code runs only at safe points while interrupts are delivered. | `kernel_hal.c` |
| `RECOMP_IRQ_SAFE_POINTS` | on with the gate | `0` disables safe-point delivery under the gate. | `kernel_hal.c` |
| `RECOMP_IRQ_SAFE_FORCE` | off | Forces delivery at a safe point. | `kernel_hal.c` |
| `RECOMP_IRQ_SAFE_MS=N` | 250 | Milliseconds the gate waits for a safe point. | `kernel_hal.c` |
| `RECOMP_DPC_ON_RAISE` | on with the gate | `0` stops DPCs running when IRQL is raised. | `kernel_hal.c` |
| `RECOMP_CPUID_NO_SIMD` | off | Hides SIMD from `cpuid`. | `kernel_hal.c` |
| `RECOMP_AC97_READY=1` | off | Reports the AC'97 codec ready and routes the APU aperture to the emulated APU. | `xbox_memory_layout.c`, `templates/new-game/src/main.c` |
| `RECOMP_DSP_ACK=va[,...]` | off | Guest addresses to acknowledge as the DSP's doorbell. | `xbox_memory_layout.c` |
| `RECOMP_ETH_LINK=0` | link up | `PhyGetLinkState` reports no cable. With a link and no network card model, a title that waits for DHCP at boot sits through its timeouts. | `kernel_xbox.c` |
| `RECOMP_DVD_STRUCTURE=1` | zeroed | Answers READ DVD STRUCTURE (SCSI `0xAD`) on the DVD device the way a DVD-ROM drive does (physical format, copyright, manufacturing, format list) instead of with zeros, and answers the Xbox security-sector read (layer `0xFE`) with the fields XAPI's media check verifies: the XBE certificate's TimeDate and the SHA-1 over the sector. For a title that reads it, rejects zeros five times and quick-reboots (`[EXIT] HalReturnToFirmware routine=2`). | `kernel_bridge.c` |

## Graphics: pushbuffer executor

The executor is itself opt-in: set `RECOMP_PB_EXEC=1` to execute the pushbuffer. See [Pushbuffer Executor](../technical/pushbuffer-executor.md).

Each `[GPU]` report has a `[GPU] time` line, the executor's wall time since the last report:

- **draws:** vertices, pixels on the executor alone, pixels pooled with the raster workers, and the rest.
- **clears.**
- **other:** flips (the present at each FLIP_STALL), methods (the rest of the pushbuffer walk), the last report (a framebuffer dump included), and waiting for the title to submit. A held flip, which the `flip hold` line counts, waits here too.

Much time waiting, with frames short of the title's rate, means the title's own code is the limit, not the GPU.

| Variable | Default | What it does | Where |
|---|---|---|---|
| `RECOMP_PB_EXEC` | off | Executes the title's pushbuffer. | `nv2a_pb_scan.c`, `xbox_memory_layout.c` |
| `RECOMP_D3D_DEVICE=<va>` | off | The guest global holding the title's XDK D3D device pointer; `py -3 -m tools.d3d_wait game/default.xbe` finds it, and `tools.env_probe` tries it itself. Answers D3D's GPU wait (device+0x2C vs `*(device+0x30)`) that otherwise stalls a title with no frames: with `RECOMP_PB_EXEC` the executor's semaphore releases land in that word; without it the word is kept equal to the write sequence (GPU always caught up). See [D3D device context](../technical/d3d8ltcg-device-context.md). A title with its own D3D keeps the pair elsewhere: `RECOMP_D3D_DEVICE=<va>:<put>:<get>` names the offsets of the write sequence and of the pointer to the GPU-read word (read them off the title's spin loop when `tools.d3d_wait` finds nothing; the values are per title and go in its `recomp.env`). | `xbox_memory_layout.c`, `nv2a_pb_exec.c` |
| `RECOMP_D3D_CAUGHT_UP=1` | off | With `RECOMP_D3D_DEVICE` and `RECOMP_PB_EXEC`, keeps the GPU reading as caught up instead of using the executor's releases. | `xbox_memory_layout.c` |
| `RECOMP_D3D_CAUGHT_UP_FILL=1` | off | With `RECOMP_D3D_DEVICE` and `RECOMP_PB_EXEC`, fills the GPU-read word up to the write sequence when the executor has consumed all submitted work (`GET == PUT`), and only when the register pair and write sequence stay unchanged across the confirmation reads. Also keeps the PGRAPH `0x400B10` fence latch aligned with the semaphore under every pushbuffer walker. Off, or set to `0`, keeps the old executor-releases-only behavior. | `xbox_memory_layout.c`, `nv2a_pb_exec.c` |
| `RECOMP_PB_SCAN` | off | Read-only survey of the pushbuffer; ranks what is not implemented. | `nv2a_pb_scan.c`, `xbox_memory_layout.c` |
| `RECOMP_PB_WALK=dma` | off | Walks the pushbuffer as the DMA engine does, which delivers D3D's software-method interrupt. | `nv2a_pb_scan.c` |
| `RECOMP_D3D_DEVICE=<va>` | off | The guest global holding the title's XDK D3D device pointer; `py -3 -m tools.d3d_wait game/default.xbe` finds it. Answers D3D's GPU wait (device+0x2C vs `*(device+0x30)`) that otherwise stalls a title with no frames: with `RECOMP_PB_EXEC` the executor's semaphore releases land in that word; without it the word is kept equal to the write sequence (GPU always caught up). See [D3D device context](../technical/d3d8ltcg-device-context.md). `<va>:<put>:<get>` names other offsets for the write sequence and the pointer to the GPU-read word: `tools.d3d_wait` prints that form for a D3D build that keeps them four bytes later, and a title with its own D3D can be given its offsets read off its spin loop. | `xbox_memory_layout.c`, `nv2a_pb_exec.c` |
| `RECOMP_D3D_CAUGHT_UP=1` | off | With `RECOMP_D3D_DEVICE` and `RECOMP_PB_EXEC`, keeps the GPU reading as caught up instead of using the executor's releases. | `xbox_memory_layout.c` |
| `RECOMP_D3D_CAUGHT_UP_FILL=1` | off | With `RECOMP_D3D_DEVICE` and `RECOMP_PB_EXEC`, sets the GPU-read word to the write sequence, in either direction (a word left ahead by a device reset spins too), when the executor has consumed all submitted work (`GET == PUT`), and only when the register pair and write sequence stay unchanged across the confirmation reads. Also keeps the PGRAPH `0x400B10` fence latch aligned with the semaphore under every pushbuffer walker. Off, or set to `0`, keeps the old executor-releases-only behavior. | `xbox_memory_layout.c`, `nv2a_pb_exec.c` |
| `RECOMP_NV2A_TRACE` | off | Shows whether `DMA_PUT` moves at all. | `xbox_memory_layout.c` |
| `RECOMP_PB_REPORT_MS=N` | 10000 | Milliseconds between `[GPU]` reports (minimum 100). Each has a `[GPU] time` line: the executor's wall time since the last report, split into draws (vertices, pixels on the executor alone and pooled with the raster workers, the rest), clears, and other: flips (the present at each FLIP_STALL), methods (the rest of the pushbuffer walk), the last report (a framebuffer dump included) and waiting for the title to submit (a held flip, which the `flip hold` line counts, waits here too). Much time waiting with frames short of the title's rate means the title's own code, not the GPU, is the limit. | `xbox_memory_layout.c` |
| `RECOMP_PB_EXEC_VERBOSE` | off | Per-batch trace. | `nv2a_pb_exec.c` |
| `RECOMP_PB_UNHANDLED_ALL` | top 10 | Lists every method the executor does not model, not only the top ten. | `nv2a_pb_exec.c` |
| `RECOMP_DEVICE_RESTART=1` | off | Starts the pushbuffer over when the title makes another graphics device, instead of running the last device's commands again. For a title that hangs after the log says `the title made another graphics device`. | `nv2a_pb_scan.c`, `xbox_memory_layout.c` |
| `RECOMP_VBLANK[=paced]` | no vblanks | Raises vblanks: a ~50 Hz tick, or `paced` for the 60 Hz schedule. `0` or empty is off. | `kernel_bridge.c` |
| `RECOMP_FLIP_PACING[=edge]` | off | Holds each flip to the vblank count. `1` holds every flip to at least one vblank, including an IMMEDIATE swap (interval 0), so a title that asks for no vblank is capped at the console's 60 Hz; `edge` uses D3D's rule (IMMEDIATE flips at once, a late frame waits for the next vblank). | `nv2a_pb_exec.c` |
| `RECOMP_PGRAPH_TRAP=1` | off | Traps D3D's software methods (a `NO_OPERATION` with a value) to the title's own graphics interrupt handler, as the GPU does, and holds the pushbuffer until the handler acknowledges (100 ms at most). D3D8 3925 flips this way, so its `Present` never returns without it. Windows only. | `nv2a_pb_exec.c`, `xbox_memory_layout.c`, `kernel_bridge.c` |
| `RECOMP_TRAP_SPIN=0` | on | With the above: waits for the acknowledgement in 2 ms steps instead of polling, and answers D3D's PFB flush only once per step. | `xbox_memory_layout.c` |
| `RECOMP_BUMP_ENV` | off | The CPU rasteriser draws the bump environment map stages (water, heat haze). Off, they read zero. The D3D11 back end always draws them. | `nv2a_pb_exec.c` |
| `RECOMP_GPU_REST=1` | off | Lets the thread that answers the title's GPU registers sleep while there is no GPU work. Without it that thread polls and takes a whole core, in menus and loading screens too. A store to one of those registers wakes it through a page fault, so under a debugger let access violations (`SIGSEGV`, or `SIGBUS` on macOS) pass to the program. Compare frame times as well as CPU use: a host may lower its clock once no core is busy all the time. Stays off beside `RECOMP_WATCH`, and on Windows before 10 1803, which has no timer for its 1 ms naps. | `nv2a_gpu_rest.h`, `xbox_memory_layout.c` |
| `RECOMP_FFP_FLIP_NORMALS` | off | Lights the side of a fixed-function mesh that faces the viewer. Not hardware behaviour. | `nv2a_pb_exec.c` |
| `RECOMP_FFP_FOG=1` | off | Fog for fixed-function batches: each vertex gets the distance `SET_FOG_GEN_MODE` asks for (radial, a plane, the specular alpha or the fog coordinate). Without it they are all at distance 0. | `nv2a_pb_exec.c` |
| `RECOMP_CLIP_NEAR_Z` | on | `0` turns off the near-plane clip. | `nv2a_pb_exec.c` |
| `RECOMP_FFP_TEXGEN=1` | off | The linear texture-coordinate generation modes, generation of Q, and the infinite viewer, for fixed-function batches. | `nv2a_pb_exec.c` |
| `RECOMP_SWIZZLED_RT` | on | `0` stops rendering into swizzled render targets. | `nv2a_pb_exec.c` |
| `RECOMP_LINES=1` | off | Draws lines, and polygons whose fill mode is "line" as outlines. Without it lines draw nothing and outlines are filled. | `nv2a_pb_exec.c` |
| `RECOMP_DEPTH_REPLACE=1` | off | Obeys depth replacement (`texm3x2depth`), which takes a pixel's depth from two textures. Off, depth is the triangle's. A back end is told. | `nv2a_pb_exec.c` |
| `RECOMP_FLAT_SHADING=1` | off | Obeys flat shading (`D3DRS_SHADEMODE`): one colour for a whole primitive. Off, colours always blend. | `nv2a_pb_exec.c` |
| `RECOMP_WINDOW_CLIP=1` | off | Obeys the eight clip rectangles (`SetScissors`). Off, only the surface clip counts. A back end is told. | `nv2a_pb_exec.c` |
| `RECOMP_NO_COMBINERS` | off | Skips the register combiners. | `nv2a_pb_exec.c` |
| `RECOMP_NO_VSH` | off | Skips vertex programs. | `nv2a_pb_exec.c` |
| `RECOMP_RASTER_THREADS=N` | auto | Worker threads for the software rasteriser, on Windows and POSIX. | `nv2a_pb_exec.c` |
| `RECOMP_FFP_LIGHTING=1` | off | The rest of the fixed function's lighting: highlights, spot cones, all colour sources, the normals' own matrix, and back colours for two-sided lighting. | `nv2a_pb_exec.c` |
| `RECOMP_TEX_BILINEAR=1` | off | CPU rasteriser blends the four nearest texels instead of taking the nearest. | `nv2a_pb_exec.c` |
| `RECOMP_TEX_ANISO=8\|16` | off | Anisotropic filtering on the CPU rasteriser; implies `RECOMP_TEX_BILINEAR`. Slower. | `nv2a_pb_exec.c` |
| `RECOMP_FFP_SKINNING=1` | off | Vertex blending for fixed-function batches (`SET_SKIN_MODE`): up to four model-view matrices a vertex. | `nv2a_pb_exec.c` |
| `RECOMP_STRIP_ALT_WINDING` | off | Odd triangles of a strip keep the strip's winding, as on hardware. | `nv2a_pb_exec.c` |
| `RECOMP_STENCIL=1` | off | The stencil test and stencil clears on the CPU rasteriser. | `nv2a_pb_exec.c` |
| `RECOMP_PB_CONST_FAST=0` | on | Sends every `SET_TRANSFORM_CONSTANT` word through the general dispatcher. | `nv2a_pb_exec.c` |
| `RECOMP_RASTER_SPANS=1` | off | CPU rasteriser takes pixels through each step in groups instead of one by one: the same picture, several times faster. | `nv2a_raster_span.h` |
| `RECOMP_RASTER_TEST` | off | Bring-up aid: draws a magenta triangle after every clear, to prove the rasteriser and presenter work. | `nv2a_pb_exec.c` |
| `RECOMP_IMAGE_BLIT=1` | off | Makes the 2D engine's copies (`NV_IMAGE_BLIT`, D3D's `CopyRects`). For a title whose 3D world is black under a HUD that draws. | `nv2a_pb_exec.c` |
| `RECOMP_FFP_TRACE` | off | Matrix and first vertices of the first fixed-function batches. | `nv2a_pb_exec.c` |
| `RECOMP_LOGIC_OP=1` | off | Obeys logic ops (`D3DRS_LOGICOP`): XOR and the like between a pixel and what is under it, instead of blending. Off, they are ignored. | `nv2a_pb_exec.c` |
| `RECOMP_VSH_TRACE=N` | 0 | Prints N vertex-program batches. | `nv2a_pb_exec.c` |
| `RECOMP_VSH_BATCH=1` | off | Runs a batch's vertex program for 8 vertices at a time instead of one, and once for a vertex that is used again. The same vertices, about 4 times faster. For titles drawn without a GPU back end. | `nv2a_pb_exec.c`, `nv2a_vsh_interp.c` |
| `RECOMP_VSH_DUMP` | off | Vertex-program constant traffic. | `nv2a_vsh_interp.c` |
| `RECOMP_VSH_DECODED=0` | on | `0` runs vertex programs through the field-by-field interpreter instead of the decoded form. | `nv2a_vsh_interp.c` |
| `RECOMP_VSH_CHECK=1` | off | Runs both vertex-program paths on every vertex and reports output that differs. `RECOMP_VSH_DUMP` also forces the field path. | `nv2a_vsh_interp.c` |
| `RECOMP_FRAME_TRACE` | off | Traces one frame in detail. | `nv2a_pb_exec.c` |
| `RECOMP_POINTS=0` | on | Leaves out points and point sprites. On, the executor draws them, as before the switch. | `nv2a_pb_exec.c` |
| `RECOMP_FRAME_TRACE_METHODS` | off | With the above: every method of the traced frame, less the bulk uploads. | `nv2a_pb_exec.c` |
| `RECOMP_VOLUME_TEXTURES=1` | off | Samples textures of three dimensions by all three coordinates. Off, such a texture is read as if it had two. | `nv2a_pb_exec.c` |
| `RECOMP_TEX_STATE` | off | Texture state per report. | `nv2a_pb_exec.c` |
| `RECOMP_TEXEL_KILL=1` | off | Obeys alpha kill and colour keys (`D3DTSS_ALPHAKILL`, `D3DTSS_COLORKEYOP`), which cut pixels out by their texel. Off, they are ignored. | `nv2a_pb_exec.c` |
| `RECOMP_TEX_DUMP=<prefix>` | off | Writes each distinct texture as a BMP, first use only. | `nv2a_pb_exec.c` |
| `RECOMP_DOT_STAGES=0` | on | The CPU rasteriser leaves the dot-product and dependent texture stages out. On, it draws them, as before the switch. The D3D11 back end always draws them. | `nv2a_pb_exec.c` |
| `RECOMP_TEX_DUMP_EVERY=N` | 0 | Dumps every Nth texture bind instead. | `nv2a_pb_exec.c` |
| `RECOMP_FB_DUMP=<prefix>` | off | Writes the draw surface as a BMP at each report. | `nv2a_pb_exec.c`, `fb_present.c` |
| `RECOMP_DEPTH_CLEAR_RECT=1` | off | Clears depth only where the title asks (`SET_CLEAR_RECT`), as two players on one screen need. Off, every depth clear fills the whole buffer. | `nv2a_pb_exec.c` |
| `RECOMP_FB_DUMP_FLIPS` | off | `1` dumps every flip; any other value names a file whose existence turns dumping on. | `nv2a_pb_exec.c` |
| `RECOMP_FIND_NAN` | off | Scans for NaN matrices at every report. | `nv2a_pb_exec.c` |
| `RECOMP_WBUFFER=1` | off | Obeys a title's W-buffer (`D3DZB_USEW`): depth is the clip w and not z. Off, depth is always z. | `nv2a_pb_exec.c` |
| `RECOMP_FIND_QUAD` | off | Scans once for quad vertices. | `nv2a_pb_exec.c` |

## Video output

| Variable | Default | What it does | Where |
|---|---|---|---|
| `RECOMP_FB_WINDOW` | off | Opens a window showing the frame buffer. | `fb_present.c`, `fb_present_sdl.c` |
| `RECOMP_FB_VA=<va>` | follows the draw surface | Pins the window to one guest address. | `fb_present.c` |
| `RECOMP_FB_WINDOW_DUMP_EVERY=N` | 0 | With `RECOMP_FB_DUMP`: dumps what the window shows every N frames. | `fb_present.c` |
| `RECOMP_WINDOW_SCALE=1..8` | 2 | Client-area scale. | `fb_present.c`, `fb_present_sdl.c` |
| `RECOMP_FULLSCREEN` | off | Starts fullscreen (Win32 and SDL presenters). | `fb_present.c`, `fb_present_sdl.c` |
| `RECOMP_HEADLESS` | off | No window and a dummy audio driver. | `fb_present_sdl.c`, `apu_sdl2.c` |
| `RECOMP_CLOSE_KEEPS_RUNNING=1` | off | Closing the window only closes it instead of exiting the process. | `fb_present.c` |
| `RECOMP_D3D_PRESENT` | off | Presents through a D3D11 swap chain. | `gpu_present.c` |
| `RECOMP_GPU_BACKEND=d3d11` | off (CPU rasteriser) | The host GPU draws what the executor decodes (Direct3D 11, Windows): render targets, depth, textures with their mip levels, the register combiners and vertex programs run as shaders. The surface each flip shows is read back into guest memory, so the window and frame dumps work as before. If the device cannot be made the CPU rasteriser draws. A `[GPU-D3D11]` line every 5 s counts draws, uploads, read-backs and shaders built. See [Render Back Ends](../technical/pushbuffer-executor.md#render-back-ends). | `gpu_d3d11.c`, `gpu_hlsl.c` |
| `RECOMP_PRESENT_VSYNC` | on | `0` turns vsync off. | `gpu_present.c`, `fb_present_sdl.c` |
| `RECOMP_PRESENT_FILTER` | default | Sampler filter for the D3D11 present. | `gpu_present.c` |
| `RECOMP_VIDEO_WIDESCREEN=1` | off | Advertises the widescreen EEPROM flag to the title. This does not resize the host window or renderer output. | `kernel_xbox.c` |
| `RECOMP_VIDEO_480P=1` | off | Advertises the 480p EEPROM flag to the title. This does not change host presentation by itself. | `kernel_xbox.c` |
| `RECOMP_FMV_HOST` | off | Plays a movie through the host player when the title asks to. A substitute for the title's own output. | `kernel_bridge.c` |
| `RECOMP_PVIDEO=1` | off | With `RECOMP_FB_WINDOW`: traps the video overlay's register page so the window draws each overlay frame and hands its bank back. Without it a movie player that presents through the overlay waits forever for its first frame to be taken. | `nv2a_mmio_hook.c` |
| `RECOMP_PVIDEO_LOG=1` | off | Prints the video overlay's pending-bank decisions (presented, or why a bank was refused) and its register state, for overlay bring-up. With `RECOMP_PVIDEO=1` it also says when the trap is set up. | `fb_present.c`, `nv2a_mmio_hook.c` |
| `RECOMP_FMV_DUMP=<prefix>` | off | Writes two frames of a movie as BMP evidence. | `video_pump.c` |

## Audio

See the [APU](../../src/apu/README.md) and [DirectSound](../../src/audio/README.md) module references.

| Variable | Default | What it does | Where |
|---|---|---|---|
| `RECOMP_APU_TRACE` | off | Voice statistics and host playback accounting. | `apu_core.c`, `apu_vp.c`, `apu_mmio_hook.c` |
| `RECOMP_AUDIO_HOST` | off | Host playback accounting without the rest of the trace. | `apu_core.c` |
| `RECOMP_APU_RING` | off | Ring monitor: finds a streaming writer that falls behind the play cursor. | `apu_vp.c` |
| `RECOMP_APU_SOLO=<voice>` | off | Mutes every other voice, to find where a sound comes from. | `apu_core.c` |
| `RECOMP_APU_VOICE_DUMP=<voice\|all>` | off | Dumps voices as raw PCM to `RECOMP_APU_VOICE_DUMP_FILE`. | `apu_vp.c` |
| `RECOMP_APU_SSL_ADVANCE` | off | `1`: a stream voice goes on through an empty segment list to the other one, and does not replay a list it has played (xemu does both). DirectSound refills the list that finished, so under xemu's rule one late packet put its lists out of step for the rest of the stream. | `apu_vp.c` |
| `RECOMP_APU_PACE_FRAMES` | on | The frame thread paces each 32-sample voice-processor frame (0.67 ms apart, as the hardware runs them), with the device queue setting the rate. `0`: one 256-sample period at a time, with the eight frames back to back, so a title waiting for a voice to stop (DirectSound's StopEx, then GetStatus) waits up to a period for the next bunch. | `apu_core.c` |
| `RECOMP_APU_HRTF_SIDES` | on | `0` mixes a 3D voice as before: its ears alternate over the four HRTF submixes, which puts it in the middle. | `apu_vp.c` |
| `RECOMP_AUDIO_WAV=<path>` | off | Records exactly what the device is given. | `apu_core.c` |
| `RECOMP_AUDIO_WAV_SECS=N` | unlimited | Caps the recording. | `apu_core.c` |
| `RECOMP_MUTE=1` | off | Silences the device only; the mix, pacing and `RECOMP_AUDIO_WAV` carry on. | `apu_core.c` |
| `RECOMP_APU_HRTF` | on | `0` turns HRTF for 3D voices off. | `apu_vp.c` |
| `RECOMP_APU_MIXDOWN_ALL` | on | `0` limits the mixdown. | `apu_dsp.c` |
| `RECOMP_APU_DSP_ACK` | auto | DSP doorbell acknowledgement: `auto` derives it, `0`/`off` disables, or a list of addresses. | `apu_dsp.c` |
| `RECOMP_APU_DSP_BOOT` | on | `0` stops loading a DSP's program into its program memory when the title releases it from reset. | `apu_dsp.c` |
| `RECOMP_AUDIO_BUF_COUNT`, `RECOMP_AUDIO_BUF_SAMPLES` | 6 x 512 (XAudio2), 4 x 512 (SDL2) | Device buffer count (2-8) and size in samples (128-4096). | `apu_sdl2.c`, `apu_xaudio2.c` |
| `RECOMP_AUDIO_SPEAKERS` | off | Plays every mix bin on its own speaker. `stereo`: the six speakers folded into two. `5.1`: six channels, and the title finds a console set to surround. `auto`: six when the device has more than two. Off, even bins play left and odd ones right. | `apu_speakers.c` |

## Input

See [xbox_input](../../src/input/README.md).

`RECOMP_INPUT_DIAG=1` also prints pad 0's state: buttons, the eight analog buttons
(A, B, X, Y, Black, White, triggers) and both sticks. It prints a line each time
a button changes or a stick moves by an eighth of its range, and once a second.

| Variable | Default | What it does | Where |
|---|---|---|---|
| `RECOMP_HID=<profiles>` | off | Windows only. Comma-separated controller profiles for port 0 when XInput has no pad. `1` or `generic`: Raw Input HID joysticks and gamepads. `triton`: Steam Controller 2026 vendor reports (codename Triton, `VID 0x28DE`, PIDs `0x1302`/`0x1303`/`0x1304`). `all`: every profile. `auto`: every vendor profile, found also when plugged in or switched on mid-game, and port 0 goes to the pad used last, XInput's or the found one (not `generic`; add it with `auto,generic`). Each profile is opt-in: `1` never turns on a vendor profile. `0` or `off`: none. Unknown names are logged and ignored. See [xbox_input](../../src/input/README.md). | `hid_profiles.c`, `raw_input_gamepad.c`, `xinput_device.c` |
| `RECOMP_KEYBOARD` | off | Keyboard acts as a controller. | `keyboard.c`, `usb_gamepad.c` |
| `RECOMP_MKB` | off | Keyboard-and-mouse layer; tuned by `RECOMP_MKB_SENS`, `_DZ`, `_ACC`, `_FULL`, `_INVERT_Y`, `_SWAP_STICKS` or an `RECOMP_MKB_INI` file. | `mkb_input.c` |
| `RECOMP_KEY_TRACE` | off | Prints the first 40 key-downs. | `keyboard_sdl.c`, `fb_present.c` |
| `RECOMP_INPUT_DIAG` | off | Reports whether the input chain is wired. | `usb_gamepad.c` |
| `RECOMP_RUMBLE` | on | `0` turns rumble off. | `ohci.c` |
| `RECOMP_USB` | off | Enables the USB controller model. | `ohci.c` |
| `RECOMP_USB_PADS=1..4` | 1 | Number of pads plugged. | `ohci.c` |
| `RECOMP_USB_PORT=0..3` | 2 with four ports | Root port the pad appears on. | `ohci.c` |
| `RECOMP_USB_HC`, `RECOMP_USB_NDP` | model default | Host-controller selection and port count. | `ohci.c` |
| `RECOMP_USB_TRACE`, `RECOMP_USB_STATS` | off | Controller trace; completions every 5 s. | `ohci.c` |
| `RECOMP_PAD_LIVE=<file>`, `RECOMP_PAD_SCRIPT`, `RECOMP_PAD_PRESS` | off | Test input: a file read live, a script, or a periodic press. | `usb_gamepad.c` |
| `RECOMP_PAD_RECORD=<file>` | off | Records every pad's report as a pad movie (`src/usb/pad_movie.h`), each change stamped with the title's flip count. F8 writes a checkpoint (`wait cp<n>`) and F7 a mark (`mark m<n>`); so does creating `<file>.wait` or `<file>.mark` (named by its first word, if any; deleted once read), for a script driving the recording. With `RECOMP_GPU_SHOT` set, both also take a screenshot. | `usb_gamepad.c` |
| `RECOMP_PAD_MOVIE=<file>` | off | Plays a pad movie back in place of the host pad, which works again once the movie ends. Waits, marks and the end are logged as `PAD-MOVIE:` lines with the frame; a mark takes a `RECOMP_GPU_SHOT` screenshot. | `usb_gamepad.c` |
| `RECOMP_PAD_CLOCK=flips\|time` | flips with `RECOMP_PB_EXEC`, else time | What pad movie frames count: the title's flips (its own frame count, through the pushbuffer executor), or host time in 60ths of a second. | `usb_gamepad.c` |
| `RECOMP_PAD_SYNC=<dir>` | off | With `RECOMP_PAD_MOVIE`: a `wait <name>` holds every pad neutral until `<dir>/<name>` exists (a test runner creates it when the screen matches); later frames count from then. Unset, waits are met at once. | `usb_gamepad.c` |
