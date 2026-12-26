# New in This Release

> **Level:** Everyone · **Read:** 3 min

**xboxrecomp vNEXT, called "vNEXT-NAME", came out in vNEXT-MONTH.** The biggest change: one command now does what used to take a whole page of steps, on Windows, Linux and macOS.

## What's new

**Getting started is much shorter**

- `start.py` checks your PC, sets up your project, recompiles your game, builds it and runs it. It also finds functions that were missed, and starts again by itself.
- It tries the most common switches one by one, and keeps the ones that get your game further.
- `tools.setup_check` tells you what is missing on your PC, and how to fix it.

**Linux and macOS**

- The starter project now builds there too. Before, it only worked on Windows.

**Your switches have a home**

- All of them are in one file, `recomp.env`, in your game's folder. Take away a `#` to turn one on. No more `set` lines.

**The picture**

- On Windows, your graphics card can now do the drawing: `RECOMP_GPU_BACKEND=d3d11`. Without it, drawing got faster too.
- Sparks, rain and other effects that games draw as dots now show up.

**Movies and controllers**

- With `RECOMP_SKIP_MOVIES=hold`, you hold the A button for a second to skip a movie.
- The 2026 Steam Controller works, and so do older gamepads that most games no longer know.

**Getting unstuck**

- A crash report always says where it crashed. There is one for a division by zero too, and for a function that keeps calling itself.
- `start.py` uses the functions that you wrote yourself.
- `tools.d3d_wait` finds the address for [the graphics wait](Fix-a-Problem#the-graphics-wait), the most common reason for a black window.
- Games that check for a real disc can start, with `RECOMP_DVD_STRUCTURE=1`.
- When one file takes too long to build, the build steps in instead of hanging for hours.

[[Game Switches]] explains each switch.

## Update to it

**1. Get the new version:**

<!-- skip: the version is already the newest one -->
```powershell
cd C:\recomp\xboxrecomp
git fetch --tags
git checkout vNEXT
```

If `git checkout` says that your changes would be overwritten, you changed a file inside xboxrecomp itself. `git stash` puts your change aside, so you can run `git checkout` again.

**2. Give your game a fresh project.** The starter project changed a lot, so this is quicker than changing the old one. Follow [[Recompile Your Game]] from Step 1, with a new folder name, such as `my-game-2`.

**3. Bring over what you made yourself:**

| In your old folder | In the new one |
|---|---|
| `src\recomp_manual.c` | The same place |
| `seeds.json` | Rename it to `seed_functions.json`, and put it in the `config` folder |
| The `set` lines in `play.cmd` | Turn on the same switches in `recomp.env` |

**4. Recompile once more**, with the [quick script from the crash page](Find-Out-Why-It-Crashes#step-1-make-a-quick-recompile-script).

## The full list

The [README](https://github.com/BearddOddity/xboxrecomp/blob/contribution/README.md#vNEXT-ANCHOR) lists every change, and the releases before this one. The [contributors page](https://github.com/BearddOddity/xboxrecomp/blob/contribution/CONTRIBUTORS.md) says who made them.

**Next:** [[Share Your Fixes]]
