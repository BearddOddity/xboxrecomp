# Ask for Help

> **Level:** Everyone · **Time:** 5 min

**Everyone who made a port got stuck many times.** Ask. A question with the right details in it often gets its answer the same day.

## Where to ask

| Your question | Where |
|---|---|
| "How do I…?", "Is this normal?", "Has anyone seen this?" | The [sp00nznet recomp Discord](https://discord.gg/CRpzGWZFcu) |
| A mistake in xboxrecomp itself: a tool stops, or the C code it writes is wrong | [Issues](https://github.com/sp00nznet/xboxrecomp/issues) on the xboxrecomp project |
| Something about `xbr` | [Issues](https://github.com/apexJCL/xboxrecomp-cli/issues) on the xbr project |
| Something on these pages is wrong or unclear | Discord |

## Before you ask

1. Look for your message on [[Fix a Problem]].
2. Search for it on Discord and in the [existing issues](https://github.com/sp00nznet/xboxrecomp/issues?q=is%3Aissue).

## What to put in your question

Copy this, fill it in, and paste it:

```text
Game: (name and region, for example "Marvel Nemesis, US version")
xboxrecomp version: (vNEXT, or what `git describe --tags` says in the xboxrecomp folder)
Windows, Linux or macOS, and which version:
Step: (for example "start.py, round 1" or "first picture")

What I did:

What happened: (copy the message as text)

What I expected:

What I already tried:

Switches that are on in my recomp.env:
```

Then add the part of the log that matters:

- **It crashed:** everything from `[CRASH]` to the end, and the 20 lines before it.
- **It stopped while recompiling or building:** open `first_boot\steps.log` in your project. Take the first line with `error` in it, and the 20 lines before it. The first error often causes all the others.
- **It's stuck:** the last 50 lines.

## Get a health report

xboxrecomp can look at its own results and list what looks suspicious. Helpers like to see it:

```powershell
cd C:\recomp\xboxrecomp
py -3 tools/doctor.py --runtime-log ..\my-game\log.txt
```

Is it about your PC, for example when something doesn't install or build? Then add the report of `py -3 -m tools.setup_check`. It saves one as `setup_check.log`.

## Good to know

- **Paste text instead of a picture of text.** Others can search it and copy it.
- **Ask about one problem at a time.**
- **Say what you changed** since it last worked.

> [!WARNING]
> **Never post game files.** That means no `.xbe`, no disc images, and no long pieces of C code that came out of a game. A few lines around the problem are fine. Don't post passwords or keys either.

## Did you find the answer yourself?

Post it where you asked, so the next person finds it too. If it could help every game, see [[Share Your Fixes]].

**Next:** [[Share Your Fixes]]
