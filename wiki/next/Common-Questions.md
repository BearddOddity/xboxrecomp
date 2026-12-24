# Common Questions

> **Level:** Everyone · **Use:** find your question

**Short answers to what people ask most.** Each one links to the page that says more.

**Jump to:** [The basics](#the-basics) · [Before you start](#before-you-start) · [While you work](#while-you-work) · [Playing your port](#playing-your-port) · [Sharing and the law](#sharing-and-the-law) · [Getting help](#getting-help)

## The basics

### What does xboxrecomp do?

It reads the program of an original Xbox game and writes it out again as C code. You build that code into a normal program for your PC. See [[How It Works]].

### Is it an emulator?

No. An emulator pretends to be an Xbox, and works through the game's code while you play. xboxrecomp translates the code once, before you play. What you run is a program made for your own PC.

### Does it work with Xbox 360 games?

No, only with games for the original Xbox (2001 to 2005). The Xbox 360 has a completely different processor. For those games, look at [XenonRecomp](https://github.com/hedge-dev/XenonRecomp).

### Do I get a finished port?

Not by itself. The tools do the translation, and you do the rest: find out why the game stops, fix it, and run it again. [[Is This For Me]] shows what that is like.

### Has anyone done this before?

Yes. Burnout 3, SSX 3, Jet Set Radio Future, Def Jam: Fight for NY and more are playable. See the [list of ports](https://github.com/BearddOddity/xboxrecomp/blob/contribution/README.md#projects-using-this-toolkit).

## Before you start

### Do I need to know how to program?

Not for your first build: you copy commands and fill in a few lines. To fix crashes you need to read some C, and you can learn that on the way. You don't need to know assembly. [[Is This For Me]] has links to free lessons.

### Can I try it without a game?

Yes. [[Practice Without a Game]] uses a tiny test file that comes with xboxrecomp. It takes about 15 minutes.

### Which game should I start with?

A small one that plays offline. [[Pick Your Game]] shows how to check yours in two minutes.

### How do I get a game onto my PC?

You make a copy of a disc you own. That copy is one large file, a disc image. [[Recompile Your Game]] unpacks it for you.

### How long does it take?

Your first build takes an evening or two. A game you can play from start to finish takes weeks or months. It depends on the game.

### Can I use Linux or macOS?

Yes. [[Set Up Your PC]] has the steps for each. Fewer games have been tried there than on Windows, so you may be the first to see a problem.

### How much disk space do I need?

About 30 GB for the tools and one game.

### Do I need Ghidra or IDA?

No. They are programs for studying code, and they can help you later. Nothing on these pages needs them.

## While you work

### My game crashes on its first run. Did I do something wrong?

No. Almost every game does. Each crash tells you the next thing to fix. Go on with [[Find Out Why It Crashes]].

### Can I change the code that the tools wrote?

Don't change the files in `src\recomp\gen`. They are written again each time you recompile, and your change is gone. Put your own version of a function in `src\recomp_manual.c` instead. [[Find Out Why It Crashes]] shows how.

### Do I need every RECOMP_ switch?

No. Most games need a few, and `start.py` finds the most common ones for you. Look at [[Game Switches]] when your game gets stuck.

### Can I put my game in the xboxrecomp folder?

Better not. Give each game its own folder next to it. Then you can update xboxrecomp without touching your game.

## Playing your port

### Can I use a controller?

Yes. A controller that works in other games works here too, and so does your keyboard. Turn on `RECOMP_USB=1` and `RECOMP_KEYBOARD=1` in `recomp.env`. [Stage 5](Get-to-the-Title-Screen#stage-5-the-menu-answers-you) of [[Get to the Title Screen]] has the keys.

### Where are my saves?

In your project's `game` folder. To keep them somewhere else, set `RECOMP_SAVE_DIR` to the full path of a folder.

### Can I play online?

No. The Xbox Live service for these games is gone, and xboxrecomp doesn't replace it.

### Does it run on a Steam Deck?

Several ports do, through Proton, the part of SteamOS that runs Windows programs. [[Build With xbr]] can make a version for it.

## Sharing and the law

### Is this legal?

xboxrecomp is a set of tools and documents. It has no game code in it. You need your own copy of every game you use it on. This is not legal advice, and the rules differ from country to country.

### Can I share my port?

Share your project: your fixes, your settings and your notes. Don't share game files, the `.exe`, or the code in `src\recomp\gen`, because those are made from the game. People who want to play bring their own copy. [[Put Your Port on GitHub]] sets this up safely.

### May I use xboxrecomp in my own project?

Yes. It has the MIT licence, which lets you use, change and share it as long as you keep the licence text with it. Two parts, the sound chip code and one list of graphics chip names, come from another project and have the LGPL licence. The [NOTICE](https://github.com/BearddOddity/xboxrecomp/blob/contribution/NOTICE) says exactly which files.

## Getting help

### Where can I ask a question?

On the [Discord](https://discord.gg/CRpzGWZFcu). [[Ask for Help]] has a message you can fill in, so that people can help you right away.

### I found a mistake in this Wiki

Please tell us on the [Discord](https://discord.gg/CRpzGWZFcu), and name the page.

**Next:** [[Every Doc in Plain Words]]
