# New in This Release

> **Level:** Everyone · **Read:** 3 min

**xboxrecomp v0.19.0, called "Out of Turn", came out in December 2026.** Many of its fixes are for things that happened in the wrong order, which is where the name comes from.

## Update to it

Do you have an older version? Open PowerShell and type:

<!-- skip: the version is already the newest one -->
```powershell
cd C:\recomp\xboxrecomp
git fetch --tags
git checkout v0.19.0
```

Then recompile your game with the new version:

<!-- skip: the version is already the newest one -->
```powershell
cd C:\recomp\my-game
.\recompile.cmd
```

Your own fixes stay as they are. They're in your game's folder, not in xboxrecomp.

If `git checkout` says that your changes would be overwritten, you changed a file inside xboxrecomp itself. `git stash` puts your change aside, so you can run `git checkout` again.

## What gets better in your game

**The picture**

- Lights, shadows and reflections work in more games. Splinter Cell shows this best: its lamps now cast real shadows, and its windows reflect the world.
- Traffic lights and headlights appear in Burnout 3, and its title screen and videos no longer have streaks.
- Halo's crosshair, shield bar and motion tracker look right.
- The tall white shapes in Fable's cutscenes are gone.

**The sound**

- Less crackling on Windows, macOS and Linux.
- The music in Jet Set Radio Future no longer drops out, and the game no longer freezes after a few minutes.

**Getting stuck**

- Halo gets past its first picture, with `RECOMP_PGRAPH_TRAP=1` (Windows only).
- Fable no longer freezes at the end of its intro movies.
- MechAssault no longer stops at the end of a mission.

**Speed**

- Some games draw faster. Crash Tag Team Racing shows about 30% more pictures per second.
- Building is much quicker for games with very large functions. Burnout 3 went from 7 minutes to 1 minute and 17 seconds. The `recompile.cmd` from [[Recompile Your Game]] turns this on.

## New switches

| Switch | What it does |
|---|---|
| `RECOMP_ETH_LINK=0` | Tells the game that no network cable is plugged in, so it doesn't wait for one |
| `RECOMP_PGRAPH_TRAP=1` | Gets some early Xbox games past their first picture (Windows only) |
| `RECOMP_MUTE=1` | Turns the sound off while you test |
| `RECOMP_PAD_RECORD`, `RECOMP_PAD_MOVIE` | Record what you press, and play it back later. Handy for testing the same moment again and again |

[[Game Switches]] explains how to use a switch.

## The full list

49 changes went into this release. The [README](https://github.com/sp00nznet/xboxrecomp/blob/v0.19.0/README.md#v0190--out-of-turn-december-2026) lists each one, and the releases before it. The [contributors page](https://github.com/sp00nznet/xboxrecomp/blob/v0.19.0/CONTRIBUTORS.md) says who made them.

**Next:** [[Share Your Fixes]]
