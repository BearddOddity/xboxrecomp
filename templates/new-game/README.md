# YOUR_GAME_NAME

<!-- template -->
> **Starting a new game?** This is the xboxrecomp game template.
>
> 1. Click **Use this template** (top right) and make your repo. Private is fine.
> 2. Clone your new repo and open a terminal in it.
> 3. Run the one command below. It adds the rest of the project and fills it in
>    from your `default.xbe`, this README's title included.
<!-- /template -->

A static recompilation of an original Xbox game, made with
[xboxrecomp](https://github.com/sp00nznet/xboxrecomp). You need your own copy
of the game: no game files are in this repo, and none may be added to it.

## Build it

```bash
py -3 start.py --game-dir "D:/games/My Game"       # Windows
python3 start.py --game-dir ~/games/my-game        # Linux, macOS
```

`--game-dir` is the folder your game was extracted to, the one with
`default.xbe` in it.

`start.py` gets the SDK, checks this PC has the build tools and says how to fix
what is missing, then lifts, builds and probes the game. The first run can take
an hour. Run it again after a pull; it never overwrites a file you edited.

## What is where

| Path | What |
|---|---|
| `src/main.c` | Starts the game: entry point, paths |
| `src/recomp_manual.c` | Functions replaced by hand |
| `recomp.env` | The `RECOMP_*` switches this game needs |
| `config/seed_functions.json` | Functions the lifter missed, found by running the game |
| `game.toml` | The SDK commit this game builds with (`[toolkit]`), when `start.py` got the SDK |
| `src/recomp/gen/`, `first_boot/`, `game/` | Generated code, logs, your game files. Never committed |

## The SDK

- **Get a newer one:** `py -3 start.py --update` (`python3` on Linux and macOS)
- **Fixed something in it?** Link your fork, then open a pull request from it:
  see [Game Repo Workflow](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/GAME_REPO_WORKFLOW.md).

If a change names this game, it belongs here. If it helps every game, it
belongs in the SDK.
