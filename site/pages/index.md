---
title: Home
hide:
  - navigation
  - toc
---

<section class="hero">
<div class="hero-text">
<h1>Turn an original Xbox game into a program that runs natively on your PC.</h1>
<p class="hero-lede">xboxrecomp reads a game's x86 code and writes it out as C you can read, fix and build. No emulator. This guide takes you from nothing installed to your first build, then helps you fix each crash on the way to the title screen.</p>
<p class="hero-actions">
<a class="md-button md-button--primary" href="Is-This-For-Me/">Start your first hour</a>
<a class="md-button" href="Common-Issues/">Look up an error</a>
</p>
</div>
<figure class="hero-figure">
<!-- hero.svg -->
<figcaption>A real function from the test file in <a href="Your-First-Run/">Your First Run</a>. It adds three numbers.</figcaption>
</figure>
</section>

## Your first hour

No game needed. Do these in order.

<ol class="first-hour">
<li><a href="Is-This-For-Me/"><strong>Is this for me?</strong><span>What you need to know, and what "done" looks like.</span><em>3 min</em></a></li>
<li><a href="Set-Up-Your-PC/"><strong>Set up your PC</strong><span>Install Python, Git, CMake and a compiler, then check them.</span><em>20–40 min</em></a></li>
<li><a href="Your-First-Run/"><strong>Your first run</strong><span>Run every step on a 4 KB test file and see what good output looks like.</span><em>10 min</em></a></li>
</ol>

## Which page do I need?

<div class="pick" markdown>

| I want to… | Go to |
|---|---|
| Pick a game to work on | [Choosing a Game](Choosing-a-Game.md) |
| Set up my game's own repo | [Game Repo Workflow](Game-Repo-Workflow.md) |
| Recompile my game | [Getting Started](Getting-Started.md) |
| Fix an error message | [Common Issues](Common-Issues.md) |
| Find out why it crashes | [Debugging](Debugging.md) |
| Get from booting to the menu | [Road to the Title Screen](Road-to-the-Title-Screen.md) |
| Understand what's going on | [How It Works](How-It-Works.md) |
| Make a `game.toml` | [xboxrecomp CLI](xboxrecomp-CLI.md) |
| Ask someone | [Asking for Help](Asking-for-Help.md) |
| Send a fix back | [Contributing](Contributing.md) |

</div>

## Three rules

<ul class="rules">
<li><strong>Only use games you own.</strong> Never share XBEs, disc images or game assets.</li>
<li><strong>Your game lives in its own repo.</strong> xboxrecomp stays the same for every game. See <a href="Game-Repo-Workflow/">Game Repo Workflow</a>.</li>
<li><strong>Fixes that help every game go back to xboxrecomp</strong> through your fork and a pull request. You choose every file you send.</li>
</ul>

## Stuck?

Ask in the [sp00nznet recomp Discord](https://discord.gg/CRpzGWZFcu). [Asking for Help](Asking-for-Help.md) has a template that gets you faster answers.

This site is a guide. The detailed docs live in the [xboxrecomp repo](https://github.com/sp00nznet/xboxrecomp/blob/main/docs/INDEX.md); when they disagree, the repo wins.
