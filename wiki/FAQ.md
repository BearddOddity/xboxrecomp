# FAQ

> **Level:** Everyone · **Read:** 4 min

**Is this legal?**
The repo has tools and docs only. You must own any game you recompile. Never share game code or assets.

**How is this different from an emulator?**
An emulator runs the game's code live. xboxrecomp translates it to C ahead of time and compiles a normal program.

**Does it work on Xbox 360 games?**
No. Use [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) for 360.

**Which OS can I use?**
Windows (D3D11), Linux and macOS (OpenGL + SDL2), x86-64 or arm64.

**Do I need IDA or Ghidra?**
No. Only Python + Capstone. Ghidra/IDA are optional, for nicer function names.

**How long does a game take?**
It depends on the game. Burnout 3 took about two weeks to render 3D tracks.

**Which game should I try first?**
See [candidate-games.md](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/technical/candidate-games.md). Easier: RenderWare, single-threaded, offline, small code.

**Do I need Visual Studio?**
On Windows, for the manual route, yes (MSVC). [[xboxrecomp CLI]] can cross-build the Windows `.exe` with llvm-mingw instead, from Windows, Linux or macOS.

**How do I make a `game.toml`?**
With [xboxrecomp-cli](https://github.com/apexJCL/xboxrecomp-cli): `xbr new`. See [[xboxrecomp CLI]].

**Does it run on Steam Deck?**
Yes. Several ports run there through Proton. See the platform column in [Projects Using This Toolkit](https://github.com/sp00nznet/xboxrecomp/blob/main/README.md#projects-using-this-toolkit).

**Can I share my finished port?**
Share your **code** (your game repo). Never share game files. Players supply their own dump. xboxrecomp-cli's player wizard is built for this.

**Where do I put my game's files?**
In your own repo, never in xboxrecomp. See [[Game Repo Workflow]].

**My game crashes on first run. Is something broken?**
No, that is expected. See [[Common Issues]] and [[Debugging]].

**What licence is it?**
MIT, except the xemu-derived audio code (`src/apu/`) and `src/nv2a/nv2a_regs.h`, which are LGPL-2.1+. Linking them from your game is fine. See [NOTICE](https://github.com/sp00nznet/xboxrecomp/blob/main/NOTICE).

**Has anyone ported a game already?**
Yes, many. See [Projects Using This Toolkit](https://github.com/sp00nznet/xboxrecomp/blob/main/README.md#projects-using-this-toolkit).

**Where do I ask for help?**
The [sp00nznet recomp Discord](https://discord.gg/CRpzGWZFcu). See [[Asking for Help]] for a template.

**Can I try it without a game?**
Yes. [[Your First Run]] uses a tiny test file that ships with xboxrecomp.
