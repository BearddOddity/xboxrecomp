# Share Your Fixes

> **Level:** Everyone · **Read:** 4 min

**xboxrecomp gets better because people send back what they find.** You don't have to be an expert. Trying a new game and describing what goes wrong is one of the most useful things you can do.

## Three ways to help

| You have | What to do | What you need |
|---|---|---|
| A problem you can describe | [Report it](#report-a-problem) | 10 minutes |
| A fix in xboxrecomp itself | [Send it](#send-a-fix) | A little Git |
| Something you learned about a file format, a game or a tool | Post it on [Discord](https://discord.gg/CRpzGWZFcu) | Nothing |

Everyone who helps is listed in [CONTRIBUTORS.md](https://github.com/BearddOddity/xboxrecomp/blob/contribution/CONTRIBUTORS.md) and on the [website](https://bearddoddity.github.io/xboxrecomp/contributors/), including people who only reported a problem.

## Does it belong in xboxrecomp?

**If it only helps your game, it stays in your game's project.** If it helps every game, it belongs in xboxrecomp.

| In your game's project | In xboxrecomp |
|---|---|
| Your functions in `recomp_manual.c` | A tool that writes wrong C code |
| Your switches in `recomp.env` | A part of the Xbox's system software that was missing |
| Anything with your game's name or addresses in it | A fix in sound, graphics or input that isn't about one game |

## Report a problem

[Open an issue](https://github.com/sp00nznet/xboxrecomp/issues) and write down:

- the game, and which release of xboxrecomp you use
- what you did, and what happened
- the lines from the log that show it

[[Ask for Help]] has a form you can copy.

## Send a fix

Sending a fix is called a *pull request*. You make your own copy of xboxrecomp on GitHub, change it there, and ask the project to take your change.

**1. Make your own copy.** Open [xboxrecomp on GitHub](https://github.com/sp00nznet/xboxrecomp) and choose **Fork**.

**2. Connect it to the folder you already have.** Use your own GitHub name instead of `YOU`:

```powershell
cd C:\recomp\xboxrecomp
git remote add mine https://github.com/YOU/xboxrecomp.git
```

**3. Start from the newest version**, and give your change its own branch. A branch is a separate line of versions, so your change doesn't mix with anything else:

```powershell
git fetch origin
git switch -c fix-movie-freeze origin/main
```

**4. Make your change**, and try it with your game.

**5. Run the tests.** They need three extra packages, once:

```powershell
py -3 -m pip install pytest pefile numpy
```

<!-- skip: one of the tests fails on some processors -->
```powershell
py -3 -m pytest tools/
```

It takes two minutes. A few skipped tests are normal. `test_lifted_code_matches_the_cpu` fails on some processors, because they round numbers a little differently. If another test fails, check whether it also fails without your change.

**6. Save it and send it to your copy:**

<!-- skip: needs an account -->
```powershell
git add -p
git commit -m "Fix the freeze when a movie ends"
git push -u mine fix-movie-freeze
```

`git add -p` shows every change and asks if it should go in. Answer `y` or `n`.

**7. Ask the project to take it.** Open your copy on GitHub. It offers a **Compare & pull request** button. Write what was wrong, what you changed, and which game you tried it with.

Someone reads it, and may ask you to change something. That's normal, and not a sign that you did it badly.

**Want to go back to the release these pages are for?** Run `git switch --detach vNEXT`.

## Keep working on xboxrecomp and your game together

Do you fix things in xboxrecomp more often? Then you can keep your own copy of it inside your game's project, so your game always builds with your fixes. One command sets it up:

<!-- skip: needs an account -->
```powershell
cd C:\recomp\xboxrecomp
py -3 -m tools.new_game ..\my-game --fork https://github.com/YOU/xboxrecomp.git
```

From then on, `start.py` and `recompile.cmd` use the copy in `my-game\xboxrecomp`. The [Game Repo Workflow](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/GAME_REPO_WORKFLOW.md) explains how to work with it.

## The rules

- **No game files**, and no code copied from a game.
- **Only your own code**, or code with a licence that allows it (MIT). You may read projects like Cxbx-Reloaded to learn from them, but don't copy their code: its licence doesn't fit.
- **One fix per pull request.** It's easier to read, and quicker to accept.

The [full guide for contributors](https://github.com/BearddOddity/xboxrecomp/blob/contribution/CONTRIBUTING.md) explains the code style, the test tools, and which parts need work the most.
