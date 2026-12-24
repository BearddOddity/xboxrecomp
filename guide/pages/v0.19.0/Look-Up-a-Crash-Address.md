# Look Up a Crash Address

> **Level:** Intermediate · **Use:** look up the address in a crash report

**The address in a crash report says what kind of mistake it was.** Take the number after `Xbox VA of fault`, not the one after `fault addr`, and find it below.

```text
[CRASH] Access violation at RIP=0x7FF6A1234567, fault addr=0xCDCECDD5 (read)
  Xbox regs: eax=0x00000000 ecx=0xCDCDCDCD edx=0x00000001 esp=0x00F7FE40
  Xbox VA of fault: 0xCDCDCDD5
  in sub_001A3F50+0x2C
```

New to crash reports? Start with [[Find Out Why It Crashes]].

## First, compare it with the registers

Is one of the numbers after `Xbox regs` close to the fault address? Then that register held the bad address. In the report above it's `ecx`: `0xCDCDCDCD` + 8 is `0xCDCDCDD5`. The game wanted something 8 bytes into an object, and `ecx` never pointed to an object.

## Then, find the address

| Address | What is there | What it usually means |
|---|---|---|
| `0x00000000` to `0x00000FFF` | Nothing. A very small number means "empty" | The game used something that was never made or loaded. It only stops here with `RECOMP_TRAP_NULL=1`. Without that switch it reads a zero and goes on |
| `0x00010000` to `0x03FFFFFF` | The game itself, its stack and its memory | A crash here is rare. Look for a `WARNING` at the top of the log: part of the memory wasn't set up |
| `0x04000000` to `0x73FFFFFF` | The same memory again. On an Xbox, it repeats every 64 MB | Fine on an Xbox. Check that the top of the log says `RAM mirror: 28/28` |
| `0x74000000` to `0x7FFFFFFF` | Nothing | The address is garbage: see [Odd-looking numbers](#odd-looking-numbers) |
| `0x80000000` to `0x83FFFFFF` | Memory that the game shares with the graphics and sound chips | Look for a `WARNING` about the `contiguous window` at the top of the log |
| `0x84000000` to `0xEFFFFFFF` | Nothing | Garbage, or the game looked for a part of the Xbox's system software that isn't there |
| `0xF0000000` to `0xF3FFFFFF` | The shared memory again, used for drawing | Look for a `WARNING` about the `tiled aperture` |
| `0xFD000000` to `0xFDFFFFFF` | The graphics chip | Look for a `WARNING` about the `NV2A aperture` |
| `0xFE000000` to `0xFE0005E7` | Stand-ins for the Xbox's system functions | The game read a system function as if it were data. That needs a fix in xboxrecomp: [[Ask for Help]] |
| `0xFE800000` to `0xFEFFFFFF` | The sound, USB and network chips | Add `set RECOMP_AC97_READY=1` to `play.cmd` |
| `0xFF000000` to `0xFFFEFFFF` | The Xbox's start-up software | Look for a `WARNING` about the `flash aperture` |
| `0xFFFF0000` and up | Nothing | A negative number such as -1, usually an error code, was used as an address. Is `fault addr` a tiny number? Then see [Addresses in other lines](#addresses-in-other-lines) |

These are the addresses for most games. A big game can push some of them up a little. The lines at the top of your log always show the real ones:

```text
  Toolkit region: 0x00700000 (image ends 0x006A3F10)
  Stack: 8192 KB at Xbox VA 0x00780000 (ESP = 0x00F7FFF0)
  Contiguous window: 64 MB at Xbox VA 0x80000000
  NV2A register aperture: 16 MB at Xbox VA 0xFD000000 (zeroed, no register semantics)
  Heap: 48 MB at Xbox VA 0x00F80000-0x04000000
  RAM mirror: 28/28 views mapped (covers 1856 MB)
```

## Odd-looking numbers

| Number | What it usually is |
|---|---|
| `0xCDCDCDCD`, or a little more | Memory that was handed out, but never filled in |
| `0xDDDDDDDD`, or a little more | Memory that was already given back |
| Four pairs between `20` and `7A`, such as `0x74786574` | Text. Something wrote letters over the address. Read them from right to left: `74 65 78 74` spells "text" |
| `0xDEAD0000`, `0xBEEF0000` or close to it | A placeholder that xboxrecomp hands out for things it doesn't fully have |

In each case the function that crashed is usually fine. Find out where the bad number came from: [When the crash isn't where the problem is](Find-Out-Why-It-Crashes#when-the-crash-isnt-where-the-problem-is).

## Addresses in other lines

| Line in the log | What to do with the address |
|---|---|
| `Failed to resolve VA 0x...` | Usually a function that the tools missed. `recompile.cmd` adds it. If the address comes back every time, it was probably never a function: treat it like a crash, and find out who wanted to call it |
| `target 0x... is not code` | The game tried to call something that isn't a function, often because it's empty (`0x00000000`). The log counts how often |
| `guest stack` | Each address is in the middle of a function. Find the function that starts just before it: that's one of the callers |
| `fault addr` is tiny, such as `0x8`, or as long as `0x7FF6A1234567` | The crash is in C code, either yours or a part of xboxrecomp, and not in the game's code |

## More detail

[How Xbox memory is rebuilt on your PC](https://github.com/sp00nznet/xboxrecomp/blob/v0.19.0/docs/technical/memory-layout.md) explains each area, and why it has to be at exactly that address.

**Next:** [[Ask for Help]]
