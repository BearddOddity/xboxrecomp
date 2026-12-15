# xboxrecomp Wiki

**xboxrecomp turns an original Xbox game (`default.xbe`) into a native program** for Windows, Linux or macOS. No emulator. The game's x86 code is translated to C, then compiled.

- Current version: see the [Changelog](https://github.com/sp00nznet/xboxrecomp/blob/main/README.md#changelog)
- Community: [sp00nznet recomp Discord](https://discord.gg/CRpzGWZFcu)
- Source: [sp00nznet/xboxrecomp](https://github.com/sp00nznet/xboxrecomp)

## Start here

1. [[Game Repo Workflow]] — **where your game's files go (read before you start)**
2. [[Getting Started]] — from XBE to a running `.exe`, step by step
3. [[Common Issues]] — symptom → cause → fix, for every stage
4. [[Road to the Title Screen]] — the bring-up stages and how to know each is done

## Learn more

- [[How It Works]] — pipeline, runtime libraries, key ideas
- [[Choosing a Game]] — what makes a game easy or hard
- [[Debugging]] — tools and the fix loop
- [[Environment Variables]] — the `RECOMP_*` switches you'll use most
- [[Tools]] — every pipeline tool
- [[xboxrecomp CLI]] — `xbr` and `game.toml`
- [[Contributing]] — how to send fixes back
- [[Glossary]] — every term in one table
- [[FAQ]]

## The golden rule

> **Your game lives in its own repo. xboxrecomp stays game-agnostic.**
> Every game is an opt-in project built from [`templates/new-game`](https://github.com/sp00nznet/xboxrecomp/tree/main/templates/new-game).
> Fixes that help every game go back to xboxrecomp through a fork and a pull request.

See [[Game Repo Workflow]].

## Where the full docs live

This wiki is a map. The detailed docs stay in the repo, so they never go stale:

| Need | Doc |
|---|---|
| Every doc, plus a "by symptom" table | [docs/INDEX.md](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/INDEX.md) |
| Long walkthrough | [docs/GETTING_STARTED.md](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/GETTING_STARTED.md) |
| One guide per pipeline stage | [docs/pipeline/](https://github.com/sp00nznet/xboxrecomp/tree/main/docs/pipeline) |
| Deep dives (ICALLs, SEH, D3D, NV2A…) | [docs/technical/](https://github.com/sp00nznet/xboxrecomp/tree/main/docs/technical) |
| Xbox file formats | [docs/formats/](https://github.com/sp00nznet/xboxrecomp/tree/main/docs/formats) |
| `RECOMP_*` switches | [environment-variables.md](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/runtime/environment-variables.md) |
| Using it as a decomp splitter | [docs/DECOMP.md](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/DECOMP.md) |
| Games already ported | [README: Projects Using This Toolkit](https://github.com/sp00nznet/xboxrecomp/blob/main/README.md#projects-using-this-toolkit) |
| Picking a game | [candidate-games.md](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/technical/candidate-games.md) |
