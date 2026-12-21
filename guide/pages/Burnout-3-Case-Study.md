# Burnout 3: From a Loading Screen to 60 fps Races

> **Level:** Intermediate · **Read:** 10 min · New words? See the [[Glossary]].

**Burnout 3: Takedown went from a loading screen that never ended to full races at about 60 fps, at the game's own speed, with music, a real controller and a hold-A movie skip.** This page is how we got there, step by step, so the same fixes help your game.

Every fix below is generic: no switch names a game. A fix that changes what a game does is a switch, off unless the game turns it on in its own `recomp.env`. The speed fixes with no switch change no picture and no timing (each has a test that proves it). Every number on this page comes from a run on a real Windows PC (logs, screenshots, or someone playing), not from a guess.

Switches marked * are new: see the note at the end of the page.

## Where it stands (20 Dec 2026)

| Area | State | How we know |
|---|---|---|
| Boot, intro movies, loading, title | Works | Reached in run 65 and in every race run since |
| Menus, profile save, settings | Works | Every Driver Details page opened; a profile saved to `u:\`; a setting changed, confirmed and read back |
| Controller | Works, Steam Controller 2026 included | A physical Steam Controller drove all the menus and a race |
| Races | Play at **58–60 fps** | 6-minute race run: average 57.9 fps, with short dips to 31–42 at crash scenes |
| Game speed | Native, not sped up | Lap time on the wall clock matched the game's own lap clock |
| Race music | Plays; no more slowed, garbled replays | Sound counters over whole races (below) |
| Skip a movie | Hold A for 1 s | Training movie skipped; holding A on a menu does not end its background movie |
| Long races | **Sometimes freeze** about 5 min in | Seen in about 1 of 4 long runs. Being traced |
| Fresh build | Not proven yet | The game's switches were picked by hand and with tools; a run from an empty `recomp.env` is in progress |

## The road, step by step

Each row is one wall we hit, in the order we hit it.

| # | What we saw | Why | Fix |
|---|---|---|---|
| 1 | Loading screen after the last intro movie never ends | D3D waits for a "GPU has read up to here" word. Our GPU had finished all the work, but nothing moved the word forward | `RECOMP_D3D_CAUGHT_UP_FILL=1` *: when the GPU has caught up, fill the word up to what was sent. Proof: off, the title card freezes at 0 fps (run 68); on, the game reaches menus and a race (run 65) |
| 2 | Stops on the menu's background movie (`_FEMain.xmv`) | Two game threads that never ran at the same time on the one-CPU console raced each other | `RECOMP_GUEST_LOCK=1` + `RECOMP_GUEST_CPUS=one`: one guest thread at a time |
| 3 | Steam Controller does nothing | It is not an XInput pad | `RECOMP_HID=triton` *: a controller profile for it. The game also uses `RECOMP_USB=1`, its pad model |
| 4 | Races at 6–7 fps | The CPU rasteriser (draws in software) could not keep up with a race | Three speedups to the rasteriser and vertex reuse, same pixels: about 8–9 fps. Not enough |
| 5 | Still about 9 fps | Software drawing is the limit | `RECOMP_GPU_BACKEND=d3d11` *: your graphics card draws, through Direct3D 11 (Windows). Race: about 41 fps |
| 6 | With the GPU drawing, the title screen keeps jumping to the attract movie, and races would run fast | The game counts frames. Unpaced, the title ran at 500–1000 fps, so its idle timer ran out in seconds | `RECOMP_FLIP_PACING=1` (needs `RECOMP_VBLANK=paced`): hold each frame to the 60 Hz screen, as the console does |
| 7 | A 270–340 ms hitch ("lag wall") every few seconds | The GPU thread printed its status report itself, about 100 lines at once | Report written on its own thread *. Worst frame now 46–94 ms |
| 8 | Stuck near 41 fps | The GPU thread was still busy with log lines and re-uploading vertex data | All its log lines moved off it, and Direct3D 11 buffers reused as rings *. **Race: 58–60 fps** |
| 9 | Race music slows, garbles, or drops out | A music packet that came late made the sound chip model replay the last piece | `RECOMP_APU_SSL_ADVANCE=1`: go on to the next piece, as DirectSound expects. Replays per race: 15 and 41 before, 0 after |
| 10 | Music still runs dry for moments | One game thread spun in a loop and kept the one guest CPU | Lift with `--back-edge-yield`, so a loop hands the CPU over. `tools.first_boot` * adds it when `RECOMP_GUEST_LOCK=1` is on. Empty music frames per race: 2,665 before, 792 after |
| 11 | The training movie can't be skipped, and stutters near its end | The game ignores button taps during it | `RECOMP_SKIP_MOVIES=hold` *: hold A for 1 s to end the movie playing. A "HOLD A TO SKIP" bar shows while you hold |
| 12 | Holding A on the main menu ended its background movie | The menu itself sits on a movie | The hold is dropped when the picture changes while A is held (a menu reacting), so only a movie that *is* the show ends |

### How we checked the game speed

Faster frames must not mean a faster game. We timed lap 2 of a race on the wall clock: 134–142 s. The game's own clock said 2:15.33 (135.3 s). So the race runs at the console's speed.

## The game's `recomp.env`

This is what the game turns on. Your game will need a different set; see [[What 17 Games Taught Us]] for the common ones.

| Switch | Why this game needs it |
|---|---|
| `RECOMP_AC97_READY=1` | Audio chip ready |
| `RECOMP_PB_EXEC=1` + `RECOMP_D3D_DEVICE=0x0035FB48` | The usual black-window pair. The address came from `tools.d3d_wait` |
| `RECOMP_VBLANK=paced` | 60 Hz screen clock, for movies, sound and flip pacing |
| `RECOMP_D3D_CAUGHT_UP_FILL=1` * | The loading-screen fix (step 1) |
| `RECOMP_PVIDEO=1` * | Shows movies drawn on the video overlay |
| `RECOMP_FB_WINDOW=1` | A window to see the game in |
| `RECOMP_GPU_BACKEND=d3d11` * | The graphics card draws (step 5) |
| `RECOMP_FLIP_PACING=1` | Frames held to 60 Hz (step 6) |
| `RECOMP_AUDIO_BUF_COUNT=8` + `RECOMP_AUDIO_BUF_SAMPLES=1024` | A bigger sound queue on the PC side |
| `RECOMP_APU_SSL_ADVANCE=1` | Race music (step 9) |
| `RECOMP_USB=1` | The pad model the game talks to |
| `RECOMP_HID=triton` * | The owner's Steam Controller. This one belongs to your PC, not the game |
| `RECOMP_GUEST_LOCK=1` + `RECOMP_GUEST_CPUS=one` | One guest thread at a time (step 2) |

The movie skip (`RECOMP_SKIP_MOVIES=hold`) is a player's choice, so it is set when you run, not in the file.

## Still open

| Problem | What we know |
|---|---|
| A race sometimes freezes about 5 min in | About 1 of 4 long runs. The picture stops and the engine sound drones on one note. The main thread loops on a lock and a short sleep. The next runs record where it is stuck |
| Short silences in the race sound | One recorded race had a few 1–4 s silences about 1 min in. Likely short stalls of the same kind as the freeze |
| One crash at 228 s | Seen once: the game read address `0x7FFFFFFF`. Not seen again yet |
| Grey "TV static" over the car in the garage | Seen on the CPU rasteriser. Not checked again on the GPU path |
| A fresh build that finds every switch by itself | `env_probe` now finds most of them, `RECOMP_GPU_BACKEND` and `RECOMP_FLIP_PACING` included *. Sound switches can't be judged by it yet. A full fresh run is in progress |
| Settings pages | Only Gameplay values were changed and checked. Audio, Controllers and Trax were only opened |

## What this taught us

1. **Measure first.** We added meters before every speed fix: frames per second, the longest frame, where the GPU thread spends its time, how much guest CPU is free. Each one pointed at the next wall.
2. **A faster renderer can break a game that counts frames.** Pace the flips (`RECOMP_FLIP_PACING=1`) when the game runs too fast.
3. **Never write logs on a hot thread.** A burst of log lines on the GPU thread looked exactly like a game stall.
4. **Sound bugs can be CPU bugs.** Music dropped out because a game thread kept the CPU, not because the sound code was wrong.
5. **Prove a fix by turning it off.** The loading fix was only believed after a run with it off froze again (runs 65 and 68).

## See also

- [[Environment Variables]]: every switch on this page
- [[What 17 Games Taught Us]]: the other 16 games
- [[Tools]]: `first_boot` and `env_probe`

\* New: not in upstream `main` yet. It is on the [fork's `contribution` branch](https://github.com/BearddOddity/xboxrecomp/tree/contribution) and on its way upstream.
