# What 17 Games Taught Us

> **Level:** Beginner to Intermediate · **Read:** 15 min · New words? See the [[Glossary]].

**We took 17 retail Xbox games from a fresh `default.xbe` towards their title screen, using only the toolkit.** 11 reached a title screen or menu. This page is what we learned, so your first game goes faster.

Games are named only as examples. Every fix below is generic: it can hit any game, and every switch is off unless you turn it on.

## The short version

1. **Let the tools do the first boot.** `py -3 -m tools.first_boot` lifts, builds, tries switches and adds missed functions for your one game, and repeats until nothing improves. Most of our games needed no hand code at all.
2. **Most games need the same 3 switches.** `RECOMP_PB_EXEC=1` + `RECOMP_D3D_DEVICE=<va>` + `RECOMP_AC97_READY=1`. `env_probe` finds the address and tries them for you.
3. **Give it time.** Builds take 10–25 min. Some games show their menu after 45 s, one after 150 s. A black window at 30 s is not a failure yet.
4. **Look at the picture, not the log.** `env_probe` saves `best_frame.bmp`. It tells you in one second whether you hit the title screen.
5. **A switch that "does nothing" alone may be half of a pair.** Some fixes only work together. `env_probe` tries those as one bundle.

## The results

| Result | Count | Examples |
|---|---|---|
| Title screen or menu | 11 | Backyard Wrestling 1 and 2, 50 Cent: Bulletproof, Constantine, Fallout: Brotherhood of Steel, Van Helsing, Marvel Nemesis, Red Dead Revolver, Wreckless, True Crime: NYC, X-Men Legends |
| Stuck before a useful picture | 6 | Burnout 3, Halo, Hulk, 3 Lord of the Rings games |

Two games (Wreckless, Van Helsing) were proven again from a clean SDK checkout and a brand-new project, with no hand edits.

**Update, 20 Dec:** Burnout 3 now plays full races at 58–60 fps, at the game's own speed, with music and a real controller. Every fix that changes what a game does is an opt-in switch on the fork's toolkit, set in the game's `recomp.env`. The switches were picked by hand and with tools, not yet by a fresh first boot, so it stays in the "stuck" row for now. The whole story is in [Burnout 3, step by step](#burnout-3-step-by-step) below.

## How we ran each game

One game per run: the toolkit works on one game at a time. Run these steps once for your game; you can copy this. (To test the toolkit we ran them on all 17 with a script of our own. That script is a test tool, not part of the toolkit.)

| Step | What happens | Tool |
|---|---|---|
| 1 | Make a game project from the template | `tools.new_game` (see [[Game Repo Workflow]]) |
| 2 | Lift the XBE to C | pipeline steps 1–5 (see [[Getting Started]]) |
| 3 | Build. A file that stalls the compiler is rebuilt at `/Od` by itself | `tools.build_watch` |
| 4 | Try the runtime switches, keep what helps, write them to `recomp.env` | `tools.env_probe --lock` |
| 5 | Add functions the game called but disasm missed, then go back to step 2 | `tools.seed_from_log` |

`tools.first_boot` runs steps 2–5 for one game and repeats them until nothing improves. On one game it ran unattended for 55 min and picked the right switches. See [[Tools]].

## Recipes: symptom → switches

These combos came up again and again. Put them in your game's `recomp.env`. Each row links to the full fix.

| What you see | Try | Details |
|---|---|---|
| Black window, 0 frames | `RECOMP_PB_EXEC=1` + `RECOMP_D3D_DEVICE=<va>` + `RECOMP_AC97_READY=1` | [D3D wait](Common-Issues#5-hangs-and-black-screens) |
| Crash in `DSOUND` right after the black window is fixed | add `RECOMP_AC97_READY=1` | [Hangs table](Common-Issues#5-hangs-and-black-screens) |
| Game reboots at 0 s (`HalReturnToFirmware`) | `RECOMP_DVD_STRUCTURE=1` | [Environment Variables](Environment-Variables#getting-past-boot) |
| "Problem with the disc" screen | `RECOMP_ASYNC_IO=1` | [Environment Variables](Environment-Variables#getting-past-boot) |
| Black screen during an intro movie | `RECOMP_SKIP_MOVIES=1` (leave off if the menu itself is a movie) | [Hangs table](Common-Issues#5-hangs-and-black-screens) |
| LOADING screen that never ends | all five together: `RECOMP_PB_WALK=dma`, `RECOMP_TITLE_KEVENTS=1`, `RECOMP_PGRAPH_TRAP=1`, `RECOMP_VBLANK=1`, `RECOMP_IO_APC_DEFER=1` | [Hangs table](Common-Issues#5-hangs-and-black-screens) |
| Loading stops right after a file read | `RECOMP_IO_APC_DEFER=1` | [Hangs table](Common-Issues#5-hangs-and-black-screens) |
| Title screen stays black, game still drawing | `RECOMP_HEAP_RECLAIM=1` | [Hangs table](Common-Issues#5-hangs-and-black-screens) |
| Game has its own D3D; `d3d_wait` finds nothing | `RECOMP_D3D_DEVICE=<va>:<put>:<get>` | [Environment Variables](Environment-Variables#graphics) |
| Every file open fails, log shows `[FILE] ?` | update your SDK (fixed for `RECOMP_EXT_VMA` titles) | [Common Issues](Common-Issues#4-first-run-boot) |
| LOADING screen or title card freezes after the last intro movie, 0 fps | `RECOMP_D3D_CAUGHT_UP_FILL=1` * (with the trio) | [Environment Variables](Environment-Variables#graphics) |
| 3D scenes in single-digit fps | Windows: `RECOMP_GPU_BACKEND=d3d11` * + `RECOMP_FLIP_PACING=1` + `RECOMP_VBLANK=paced` | [Environment Variables](Environment-Variables#graphics) |
| Music slows, garbles or repeats | `RECOMP_APU_SSL_ADVANCE=1` | [Environment Variables](Environment-Variables#sound) |

How often each came up, in the 10 games that reached a title screen:

- **The trio** (PB_EXEC + D3D_DEVICE + AC97_READY): almost every game.
- **DISPATCH_GATE**: about half. A one-CPU gate that stops some timing races.
- **SKIP_MOVIES**: 4 games stuck in an intro movie.
- **DVD_STRUCTURE**: games with a disc check.
- **Seeding missed functions**: every game, 2–7 functions each.

## Lessons, one by one

### 1. One file always stalls the compiler

Every game had 1–2 generated files that MSVC chewed on for hours, or that used 10+ GB of memory. `tools.build_watch` spots them (over 10 min, or over 6 GB) and rebuilds just those at `/Od`. It writes them to `slow_chunks.txt`, so the next build is fast too.

- First build: 11–26 min. Later builds: 1–9 min.
- See [Common Issues: Build](Common-Issues#3-build).

### 2. "No frames" is nearly always the GPU wait

A game that runs but never draws is usually stuck in D3D's "wait for the GPU" loop. Nothing consumes its command buffer, so it waits for ever.

- `tools.d3d_wait` reads the device address from the XBE. No disassembler needed.
- Some games keep the two fields 4 bytes later. `d3d_wait` spots that and prints the offset form for you.
- A game can have more than one global that waits like the device. The busiest is not always the right one. `d3d_wait` puts first the one whose code sends the GPU's semaphore-release command, which is the real device.

### 3. Fix one thing, the next thing shows

Past the GPU wait, games start DirectSound. With no audio chip answer, it crashes. That is why `RECOMP_AC97_READY=1` belongs in the trio.

`env_probe` handles this: when a switch crashes *after getting further*, it tries the others on top of it.

### 4. Some switches only work as a team

The never-ending LOADING screen needed **five** switches at once. Any one alone did nothing, or hung. If you test switches one by one by hand, you will never find this. `env_probe` tries known bundles as one candidate.

### 5. Movies are the most common late wall

The movie player waits for frames the toolkit can't show yet. `RECOMP_SKIP_MOVIES=1` tells the game its movie files are missing; most games just skip them.

- Fallout's main menu **is** a movie. Skipping movies there hides the menu. Check `best_frame.bmp`.

### 6. Slow is not stuck

- Van Helsing's menu shows at ~45 s.
- True Crime sat on a copyright splash at ~2 fps, then showed Press START at ~150 s.

`env_probe` now does one final 150 s run with every pick to make `best_frame.bmp`. For a game that loads for minutes, add `--final-secs 300`. For a long intro, give each test run more time with `--secs 300`.

### 7. Score more than frames

Frame count alone lies. A game can flip 3,000 black frames. `env_probe` ranks runs by: time alive, then files opened, then how much of the last frame is lit, then frames, then threads.

### 8. Failed file opens are often fine

Games probe for optional files in several folders. One game had about 290 misses and still reached its title screen. Worry only if the game stops right after a miss. See [False alarms](Common-Issues#8-false-alarms-looks-broken-isnt).

### 9. Find the wait that never returns

`RECOMP_WAIT_LOG=1` with `RECOMP_WATCHDOG_SECS=10` lists every thread **still** blocked, with its handle. That turned "it's frozen" into "it waits on this event" in minutes. See [[Debugging]].

### 10. Write the fix once, for every game

Every gap we hit became a generic switch or tool, with a test, and no game's addresses in the SDK. The per-game part is one line in that game's `recomp.env`. Do the same when you send a fix back: see [[Contributing]].

## Burnout 3, step by step

Burnout 3 started in the "stuck" row: a LOADING screen that never ended. It now plays full races at **58–60 fps**, at the game's own speed, with music, a real controller and a hold-A movie skip. Here is each wall it hit, in order, so the same fixes help your game. Every number comes from a run on a real Windows PC.

Every fix is generic: no switch names a game. A fix that changes what a game does is a switch, off unless the game turns it on in its own `recomp.env`. The speed fixes with no switch change no picture and no timing (each has a test that proves it).

### Where it stands (20 Dec 2026)

| Area | State | How we know |
|---|---|---|
| Boot, intro movies, loading, title | Works | Reached in run 65 and in every race run since |
| Menus, profile save, settings | Works | Every Driver Details page opened; a profile saved to `u:\`; a setting changed, confirmed and read back |
| Controller | Works, Steam Controller 2026 included | A physical Steam Controller drove all the menus and a race |
| Races | **58–60 fps** | 6-minute race run: average 57.9 fps, with short dips to 31–42 at crash scenes |
| Game speed | Native, not sped up | Lap 2 took 134–142 s on the wall clock; the game's own clock said 2:15.33 |
| Race music | Plays; no more slowed, garbled replays | Sound counters over whole races (below) |
| Skip a movie | Hold A for 1 s | Training movie skipped; holding A on a menu does not end its background movie |
| Long races | **Sometimes freeze** about 5 min in | About 1 of 4 long runs. Being traced |
| Fresh build | Not proven yet | The switches were picked by hand and with tools; a run from an empty `recomp.env` is in progress |

### The walls, in order

| # | What we saw | Why | Fix |
|---|---|---|---|
| 1 | LOADING screen after the last intro movie never ends | D3D waits for a "GPU has read up to here" word. The GPU model had finished all the work, but nothing moved the word forward | `RECOMP_D3D_CAUGHT_UP_FILL=1` *. Proof: off, the title card freezes at 0 fps (run 68); on, the game reaches menus and a race (run 65) |
| 2 | Stops on the menu's background movie | Two game threads that never ran at the same time on the one-CPU console raced each other | `RECOMP_GUEST_LOCK=1` + `RECOMP_GUEST_CPUS=one` |
| 3 | Steam Controller does nothing | It is not an XInput pad | `RECOMP_HID=triton` * (a profile for it), with `RECOMP_USB=1`, the pad model the game talks to |
| 4 | Races at 6–7 fps | The CPU rasteriser (software drawing) can't keep up with a race | Three rasteriser speedups and vertex reuse, same pixels: about 8–9 fps. Not enough |
| 5 | Still about 9 fps | Software drawing is the limit | `RECOMP_GPU_BACKEND=d3d11` *: the graphics card draws (Windows). About 41 fps |
| 6 | With the GPU drawing, the title keeps jumping to the attract movie | The game counts frames. Unpaced, the title ran at 500–1000 fps, so its idle timer ran out in seconds; races would run fast too | `RECOMP_FLIP_PACING=1` with `RECOMP_VBLANK=paced`: each frame held to the 60 Hz screen, as on the console |
| 7 | A 270–340 ms hitch every few seconds | The GPU thread printed its own status report, about 100 lines at once | Report written on its own thread *. Worst frame now 46–94 ms |
| 8 | Stuck near 41 fps | The GPU thread was still busy with log lines and re-uploading vertex data | All its log lines moved off it, and Direct3D 11 buffers reused as rings *. **58–60 fps** |
| 9 | Race music slows, garbles or drops out | A late music packet made the sound model replay the last piece | `RECOMP_APU_SSL_ADVANCE=1`. Replays per race: 15 and 41 before, 0 after |
| 10 | Music still runs dry for moments | One game thread spun in a loop and kept the one guest CPU | Lift with `--back-edge-yield`; `tools.first_boot` * adds it when `RECOMP_GUEST_LOCK=1` is on. Empty music frames per race: 2,665 before, 792 after |
| 11 | The training movie can't be skipped | The game ignores taps during it | `RECOMP_SKIP_MOVIES=hold` *: hold A for 1 s. A "HOLD A TO SKIP" bar shows while you hold |
| 12 | Holding A on the main menu ended its background movie | The menu itself sits on a movie | A hold is dropped when the picture changes while A is held, so only a movie that *is* the show ends |

The game's `recomp.env` ends up with: the trio (`RECOMP_PB_EXEC=1`, `RECOMP_D3D_DEVICE=<va>` from `d3d_wait`, `RECOMP_AC97_READY=1`), `RECOMP_VBLANK=paced`, `RECOMP_D3D_CAUGHT_UP_FILL=1`, `RECOMP_PVIDEO=1`, `RECOMP_FB_WINDOW=1`, `RECOMP_GPU_BACKEND=d3d11`, `RECOMP_FLIP_PACING=1`, `RECOMP_AUDIO_BUF_COUNT=8`, `RECOMP_AUDIO_BUF_SAMPLES=1024`, `RECOMP_APU_SSL_ADVANCE=1`, `RECOMP_USB=1`, `RECOMP_GUEST_LOCK=1` and `RECOMP_GUEST_CPUS=one`. `RECOMP_HID` belongs to your PC's controller, not the game, and `RECOMP_SKIP_MOVIES=hold` is the player's choice.

### Still open on Burnout 3

| Problem | What we know |
|---|---|
| A race sometimes freezes about 5 min in | About 1 of 4 long runs. The picture stops and the engine sound drones on one note. The next runs record where it is stuck |
| Short silences in the race sound | One recorded race had a few 1–4 s silences about 1 min in. Likely short stalls of the same kind |
| One crash at 228 s | Seen once: the game read address `0x7FFFFFFF`. Not seen again yet |
| Grey "TV static" over the car in the garage | Seen on the CPU rasteriser. Not checked again on the GPU path |
| A fresh build that finds every switch | `env_probe` now finds most, `RECOMP_GPU_BACKEND` and `RECOMP_FLIP_PACING` included *. It can't judge sound switches yet. A full fresh run is in progress |

### What Burnout 3 added to the lessons

1. **Measure first.** Each speed fix came after a new meter: fps, the longest frame, where the GPU thread spends its time, how much guest CPU is free.
2. **A faster renderer can break a game that counts frames.** Pace the flips.
3. **Never write logs on a hot thread.** A burst of log lines on the GPU thread looked exactly like a game stall.
4. **Sound bugs can be CPU bugs.** Music dropped out because a game thread kept the CPU, not because the sound code was wrong.
5. **Prove a fix by turning it off.** The loading fix was believed only after a run with it off froze again.

## Still unsolved (good first puzzles)

Want to help? These are open. Each is a symptom any game might show.

| Symptom | What we know so far |
|---|---|
| Menu shows, but its button labels are not drawn | Text drawing; not traced yet |
| Black after the intro movie, game still running | The renderer skips many GPU command kinds this game uses |
| Spins on a GPU flush with a zeroed device pointer | D3D's device pointer is 0 when the wait starts |
| Loader waits on an event nothing sets | No switch moves it yet |
| Game freezes minutes into play: picture stops, sound loops drone, the GPU gets no new work | Seen in about 1 of 4 long races in one game. The main thread loops on a lock and a short sleep. Being traced with `RECOMP_WATCHDOG_SECS`, `RECOMP_WAIT_LOG` and `RECOMP_GUEST_CPU_TRACE` |
| Crash at start: a worker calls through a queue slot holding -1 | Either memory that should start as zero, or a missed function that fills the queue |
| Loading bar stops | A music stream is opened but never serviced |

Found a fix? See [[Contributing]], or say so on [Discord](https://discord.gg/CRpzGWZFcu).

## Where these tools live

`first_boot`, `env_probe`, `build_watch`, `d3d_wait`, `recomp.env` and the switches marked * on this page and on [[Environment Variables]] are not in upstream `main` yet. Each is on its way upstream as its own pull request (`first_boot` follows once `env_probe` and `build_watch` are in). Until they merge, get them from the fork's [`contribution` branch](https://github.com/BearddOddity/xboxrecomp/tree/contribution).

## Read next

- [[Road to the Title Screen]]: the stages, and how to know each is done
- [[Common Issues]]: every symptom and fix in one place
- [[Environment Variables]]: what each switch does
