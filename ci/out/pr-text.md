## What

`RECOMP_GPU_REST=1` lets the thread that answers the title's GPU registers sleep while there is nothing to do. Today it takes one whole core for as long as the title runs, in menus and loading screens too. Off by default.

| GPU thread, off → on | Windows x64 | Linux x64 | Linux arm64 |
|---|---|---|---|
| idle | 99 → 1 % of a core | 100 → 1 % | 100 → 0.3 % |
| idle, with a 60 Hz vblank | 99 → 1.5 % | 100 → 2 % | 100 → 1.5 % |
| 60 frames a second, 80 kicks each | 99 → 49 % | 100 → 49 % | 100 → 49 % |
| 60 frames a second, 40 kicks each, then 6,800 kicks a second without work while they wait for the flip | 99 → 14 % | 100 → 14 % | 100 → 13 % |

| The title's own time, off → on (medians) | Windows x64 | Linux x64 | Linux arm64 |
|---|---|---|---|
| first kick after 2 to 16 ms of rest | 0.2 → 18 to 28 µs | 0.6 → 25 to 44 µs | 0.5 → 23 to 25 µs |
| a kick without work | 0.2 → 4 µs | 0.5 → 5 µs | 0.5 → 3 µs |

## Why

A register is plain memory, so a store to it wakes nobody, and the thread has to keep looking. That core is then missing for the title's own threads, and on a laptop it costs battery and heat. What a sleeping GPU thread is worth in real play, recomplicated has measured with one that sleeps in another way: [numbers in the comments](https://github.com/sp00nznet/xboxrecomp/pull/513#issuecomment-8127700412).

## How

- After 0.2 ms without work, the register pages the thread answers become read-only and it sleeps. In play nearly every wait for the next submission is either under 50 µs or over 1 ms (ten titles, logged by recomplicated), so a longer time would save hardly any wake.
- The next store to one of them faults. The handler opens the pages, wakes the thread, waits until it is looking again, and lets the store run.
- A kick does not wait for that. The handler makes its two stores itself and wakes the thread only when there is work: a flush is answered on the spot (not while a flip is held), and a `DMA_PUT` that has not moved is stepped over. Titles kick like that over and over while they wait for a flip.
- With every core of the host busy, a yield can cost the thread its turn for milliseconds. So it does not yield any more once it has slept, and when it was woken on the title's own core it gives that core back at once, or after 0.1 ms if a store still has to run.
- It wakes every millisecond anyway, so `KeTickCount` and the words that are polled in RAM keep moving.
- It stays off beside `RECOMP_WATCH`, leaves the PGRAPH page alone under `RECOMP_PGRAPH_TRAP`, and on Linux and macOS switches itself off when another fault handler was installed over its own.
- On Windows before 10 1803 it stays off: there is no timer there for a 1 ms sleep.
- macOS on Intel has no decoder for the two stores. A kick wakes the thread there each time, as any other store does.

The price is the first kick after a pause (second table). Please compare frame times as well as CPU use: a host may lower its clock once no core is busy all the time, and recomplicated saw that on a handheld.

On a busy host it is the other way round. With one busy thread beside it for every core, and 40 kicks sent in the first 2 ms of each frame, the last of them was mostly through 0.1 to 3 seconds late with the switch off. With it on, it is 2 to 8 ms after the frame has begun (medians).

## Testing

- New test `tests/nv2a_gpu_rest`: each step alone, three threads storing at once while it goes to sleep and wakes, and the whole runtime with the switch on.
- Every C test passes with this change alone on `main`, with the switch off and on: Windows x64 (MSVC), Linux x64 and arm64 (gcc), and macOS on Intel and on Apple Silicon (clang). What fails on `main` fails here too: `nv2a-ffp-backend` on Linux arm64, and `kernel_cs_wakeup` builds on Windows only. `vblank_ack_test` fails now and then on the Intel Mac, on `main` too, and passes when repeated.
- Both Macs are virtual ones on GitHub. On the Apple Silicon one the first kick after a rest takes 21 to 49 µs. On the Intel one threads wake late with or without this change, and it takes 0.15 to 0.3 ms.
- The main menu of a real title (Windows, software path), on a larger test build with this change in it: 30 fps and the same frame times with the switch off and on. The GPU thread went from 98 to 25 % of a core, the whole process from about 4 cores to 3.2. No crash in ten runs with the switch on.
- The runs on Apple Silicon and with the real title came before one last small rule, for a store that still has to run on a busy host. Windows, Linux and the Intel Mac were tested with it.
- Not tested: real play, a handheld, and a real Mac.
- Merges clean with `main`.

**Game-agnostic and independent:** no title checks, and it stands alone on `main`. `docs/runtime/environment-variables.md` has a row for it, and `docs/technical/pushbuffer-executor.md` says how it works.

Thanks to recomplicated for the numbers from real play and for the case with many kicks, and to dimitris-lagos for two good questions and for the idea that the trap can answer a flush by itself.

🤖 Generated with [Claude Code](https://claude.com/claude-code)
