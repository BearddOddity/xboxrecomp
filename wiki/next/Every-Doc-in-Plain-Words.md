# Every Doc in Plain Words

> **Level:** Everyone · **Use:** look up a document

**This page lists every document in xboxrecomp vNEXT, with a sentence on what each one is for.** They are written for people who already know the subject, so they use technical words. This Wiki covers the same ground in plain language, and you can build a port without reading any of them.

**Jump to:** [Good ones to read first](#good-ones-to-read-first) · [The steps](#the-steps-one-by-one) · [How your code is translated](#how-your-code-is-translated) · [How the Xbox is copied](#how-the-xbox-is-copied) · [Graphics](#graphics) · [Files and formats](#files-and-formats) · [The parts of the runtime](#the-parts-of-the-runtime) · [Tools](#tools) · [Microsoft's own recompiler](#microsofts-own-recompiler) · [About the project](#about-the-project)

## Good ones to read first

| Document | What it's for |
|---|---|
| [Getting Started](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/GETTING_STARTED.md) | The whole route from `.xbe` to a running game, with all the technical detail that [[Recompile Your Game]] leaves out |
| [Game Repo Workflow](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/GAME_REPO_WORKFLOW.md) | Three ways to set up your project: from a template on GitHub, with your own copy of xboxrecomp, or by hand |
| [Iterative Debugging](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/pipeline/06-debugging.md) | How experienced people hunt down a crash. Read it after [[Find Out Why It Crashes]] |
| [Environment Variables](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/runtime/environment-variables.md) | Every `RECOMP_` switch. [[Game Switches]] has the ones you're most likely to need |
| [Lessons Learned](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/lessons-learned.md) | What worked and what didn't while porting Burnout 3 |
| [Documentation Index](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/INDEX.md) | The project's own list, with a table that goes from a symptom to the right document |

## The steps, one by one

One document for each step that `start.py` does for you.

| Document | What it's for |
|---|---|
| [1: Parsing XBE Files](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/pipeline/01-xbe-parsing.md) | Getting the `.xbe` off a disc, and reading what's in it |
| [2: Disassembly](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/pipeline/02-disassembly.md) | How the tools find functions, and why they sometimes miss one |
| [3: Function Identification](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/pipeline/03-function-id.md) | How the tools recognise code that comes from known libraries |
| [4: Lifting](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/pipeline/04-lifting.md) | How each Xbox instruction becomes a line of C |
| [5: Building the Runtime](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/pipeline/05-runtime.md) | Connecting your game to the parts that act like an Xbox, and replacing functions with your own |

## How your code is translated

| Document | What it's for |
|---|---|
| [The Register Model](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/register-model.md) | How the Xbox processor's storage slots and stack work in C |
| [Indirect Calls](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/indirect-calls.md) | Calls whose target is only known while the game runs, and why they cause most first crashes |
| [Exception Handling](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/seh-handling.md) | What happens when a game catches its own errors |
| [Recovering a Split Function](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/function-coalescence.md) | What to do when the tools cut one function in two |
| [Splitting Huge Functions](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/function-splitting.md) | Making a slow build faster by cutting very large functions into pieces |
| [RTTI Recovery](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/rtti-recovery.md) | Finding class names that the game still carries |
| [Conformance Testing](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/conformance-testing.md) | How the project proves that the translated code does the same as the real processor |

## How the Xbox is copied

| Document | What it's for |
|---|---|
| [Runtime Guide](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/runtime/README.md) | The four things that every game needs: memory, system software, graphics and controllers |
| [Memory Layout](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/memory-layout.md) | How the Xbox's memory is set up on your PC. The technical side of [[Look Up a Crash Address]] |
| [Kernel Replacement](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/kernel-replacement.md) | How the Xbox's system software is replaced, and the traps to look out for |
| [Debugging With xemu](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/xemu-debugging.md) | Comparing your port with the same game in the emulator xemu |

## Graphics

| Document | What it's for |
|---|---|
| [Pushbuffer Executor](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/pushbuffer-executor.md) | What `RECOMP_PB_EXEC` does: carrying out the game's drawing commands |
| [D3D8LTCG Device Context](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/d3d8ltcg-device-context.md) | Where Microsoft's graphics library keeps its data, and the exact way to answer the graphics wait |
| [D3D8 to D3D11](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/d3d-translation.md) | Turning the Xbox's drawing calls into ones that Windows knows |
| [NV2A Shaders](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/nv2a-shaders.md) | Turning the graphics chip's small programs into modern ones |

## Files and formats

| Document | What it's for |
|---|---|
| [XBE File Format](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/formats/xbe.md) | Every field in an `.xbe` file |
| [Kernel Exports](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/formats/kernel-exports.md) | The functions that the Xbox's system software offers to games, with their numbers |
| [Disc Images](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/formats/disc-image.md) | How files are stored on an Xbox disc, and how to get them out |

## The parts of the runtime

One document for each library that your game is built with.

| Document | What it's for |
|---|---|
| [All of them together](https://github.com/BearddOddity/xboxrecomp/blob/contribution/src/README.md) | How the libraries fit together, and how to build them |
| [Kernel](https://github.com/BearddOddity/xboxrecomp/blob/contribution/src/kernel/README.md) | Files, memory, threads and saves |
| [Graphics chip](https://github.com/BearddOddity/xboxrecomp/blob/contribution/src/nv2a/README.md) | The copy of the Xbox's graphics chip, the NV2A |
| [Direct3D](https://github.com/BearddOddity/xboxrecomp/blob/contribution/src/d3d/README.md) | Drawing for games that call Direct3D directly |
| [Sound chip](https://github.com/BearddOddity/xboxrecomp/blob/contribution/src/apu/README.md) | The copy of the Xbox's sound chip |
| [DirectSound](https://github.com/BearddOddity/xboxrecomp/blob/contribution/src/audio/README.md) | Sound for games that call DirectSound directly |
| [Input](https://github.com/BearddOddity/xboxrecomp/blob/contribution/src/input/README.md) | Controllers and the keyboard, with a list of every key |

## Tools

[[What Each Tool Does]] is the short version of these.

| Document | What it's for |
|---|---|
| [Tools Reference](https://github.com/BearddOddity/xboxrecomp/blob/contribution/tools/README.md) | Every tool, with its options and what it writes |
| [Ghidra Naming](https://github.com/BearddOddity/xboxrecomp/blob/contribution/tools/ghidra_naming/README.md) | Getting real function names from the program Ghidra |
| [IDA Naming](https://github.com/BearddOddity/xboxrecomp/blob/contribution/tools/ida_naming/README.md) | The same, with the program IDA |
| [Debug Symbols](https://github.com/BearddOddity/xboxrecomp/blob/contribution/tools/debug_symbols/README.md) | Finding out which source file a function came from, if the game still has those names |
| [Diff](https://github.com/BearddOddity/xboxrecomp/blob/contribution/tools/diff/README.md) | Finding the first difference between two runs of one function |
| [Decompilation Guide](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/DECOMP.md) | Using the tools for a different job: rewriting a game's source code by hand |
| [Visual C++ Under Wine](https://github.com/BearddOddity/xboxrecomp/blob/contribution/tools/conformance/msvc-wine/README.md) | Running the processor tests with Microsoft's compiler on Linux |

## Microsoft's own recompiler

Microsoft made a recompiler too, for playing old Xbox games on newer systems. These documents study how it works.

| Document | What it's for |
|---|---|
| [Overview](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/ms-fusion-recompiler.md) | How Microsoft's recompiler is built, and how it compares with xboxrecomp |
| [The code it writes](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/ms-fusion-codegen-teardown.md) | A close look at its output |
| [Four games compared](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/ms-fusion-corpus.md) | What stays the same from game to game, and what differs |
| [What to learn from it](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/ms-fusion-adoption-plan.md) | The plan for using those findings in xboxrecomp |
| [Unpacking one of its games](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/svod-extraction.md) | Getting the original `.xbe` out of such a package |

## About the project

| Document | What it's for |
|---|---|
| [README](https://github.com/BearddOddity/xboxrecomp/blob/contribution/README.md) | The front page: what xboxrecomp is, which games people have ported, and what each release changed |
| [Contributing](https://github.com/BearddOddity/xboxrecomp/blob/contribution/CONTRIBUTING.md) | How to send in a change. [[Share Your Fixes]] is the short version |
| [Contributors](https://github.com/BearddOddity/xboxrecomp/blob/contribution/CONTRIBUTORS.md) | Everyone who helped, and what they did |
| [Notice](https://github.com/BearddOddity/xboxrecomp/blob/contribution/NOTICE) | Which parts come from other projects, and their licences |
| [Candidate Games](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/candidate-games.md) | What makes a game easy or hard to port. The technical side of [[Pick Your Game]] |
| [Gap Analysis](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/gap-analysis.md) | What the emulator xemu can do that xboxrecomp can't yet |
| [Burnout 3 Reunification](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/burnout3-reunification.md) | The plan to bring the first ported game back onto today's toolkit |

**Next:** [[New in This Release]]
