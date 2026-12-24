# Put Your Port on GitHub

> **Level:** Beginner · **Time:** 15 min

**You keep a safe copy of your work online, with every version you ever saved.** When a fix breaks something, you can go back. When your PC breaks, your work is still there.

You need a free [GitHub account](https://github.com/signup), and Git from [[Set Up Your PC]].

> [!IMPORTANT]
> **Only your own work goes online.** That is your fixes, your scripts and your notes. These stay on your PC:
> - the game's files
> - the C code in `src\recomp\gen`, because it's made from the game
> - the finished `.exe`, because it contains the game's code too
>
> The starter project already tells Git to leave all of these out.

## Step 1: Make an empty project on GitHub

1. Go to [github.com/new](https://github.com/new).
2. Give it a name, for example `my-game-recomp`.
3. Choose **Private**. You can make it public later.
4. Don't add a README, a `.gitignore` or a licence. The page should stay empty.
5. Choose **Create repository**. Git calls a project a *repository*, or *repo* for short.

## Step 2: Tell Git who you are

You only do this once per PC. This name and address become part of every version you save:

```powershell
git config --global user.name "Your Name"
git config --global user.email "you@example.com"
```

If your project becomes public, others can see that address. GitHub can give you one that hides your own: open your [email settings](https://github.com/settings/emails) and look for the one that ends in `noreply.github.com`.

## Step 3: Leave your log out too

Open the list of things that Git skips:

```powershell
cd C:\recomp\my-game
notepad .gitignore
```

Add this at the end, and save:

<!-- append: ../my-game/.gitignore -->
```text
# The log of the last run
log.txt
```

## Step 4: Save your first version

```powershell
git add -A
git status
```

`git status` lists what will be saved. **Read that list.** It should have only small files like these:

```text
	new file:   .gitignore
	new file:   CMakeLists.txt
	new file:   README.md
	new file:   play.cmd
	new file:   recomp.env
	new file:   src/main.c
	new file:   src/recomp_manual.c
	new file:   start.py
```

If you see anything from the game, stop and [[Ask for Help]]. Otherwise, save it:

```powershell
git commit -m "First version"
```

## Step 5: Send it to GitHub

Copy the address of your project from its GitHub page, and use it here:

<!-- skip: needs an account -->
```powershell
git branch -M main
git remote add origin https://github.com/YOU/my-game-recomp.git
git push -u origin main
```

The first time, a window opens and asks you to sign in to GitHub. After that, reload your project's page. Your files are there.

## After every fix

Did the game get further? Save that version:

<!-- skip: needs an account -->
```powershell
git add -A
git commit -m "Skip the intro movie, reaches the title screen"
git push
```

Write what the game does now. In three months, that is what you want to know.

**Did a change make things worse?** This puts every file back to the version you saved last. What you changed since then is gone:

<!-- skip: throws work away -->
```powershell
git restore .
```

## Write a short README

`README.md` in your project folder is the first thing people see on GitHub. `start.py` already wrote one with the name of your game. Four more things are enough:

- which game it is, and from which region
- how far it gets, with a picture if you like
- which release of xboxrecomp you use, for example **vNEXT**
- that people need their own copy of the game

## Work on another PC

1. Do [[Set Up Your PC]] there, with the same release of xboxrecomp.
2. Get your project, next to the xboxrecomp folder:
   <!-- skip: needs an account -->
   ```powershell
   cd C:\recomp
   git clone https://github.com/YOU/my-game-recomp.git my-game
   ```
3. Copy your `game` folder into it.
4. Run `py -3 start.py` in it.

## Make it public

When you're ready, open **Settings** on your project's page and scroll down to **Change visibility**. Then tell people about it on [Discord](https://discord.gg/CRpzGWZFcu). Others may want to help, or be glad to learn from your fixes.

**Did you fix something in xboxrecomp itself?** That doesn't belong in your game's project. Send it back, so every game gets it: [[Share Your Fixes]].

**Next:** [[Share Your Fixes]]
