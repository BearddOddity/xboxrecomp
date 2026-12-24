# Pick Your Game

> **Level:** Beginner · **Read:** 4 min

**For your first port, pick a small game that works offline.** Pick one you like, too: you'll be looking at it for a while.

## What makes a game easier

| | Easier | Harder |
|---|---|---|
| **Size of its code** | Under 2 MB | Over 4 MB |
| **Online play** | Plays offline | Needs Xbox Live to start |
| **Engine** | RenderWare, which many games share and people already know | An engine made for that one game |
| **Doing many things at once** | One main thread | Many threads that wait for each other |
| **Release date** | 2003 or later | 2001 to 2002, when Microsoft's libraries were still changing |
| **What others know about it** | People already mod it and describe its files | Nobody has looked into it yet |

A *thread* is one line of work inside a program. The more threads there are, the more can get stuck waiting.

A harder game isn't impossible. Expect it to take longer, and expect to learn more on the way.

## Has someone already started?

Look at the list of [projects that use this toolkit](https://github.com/BearddOddity/xboxrecomp/blob/contribution/README.md#projects-using-this-toolkit), and ask on [Discord](https://discord.gg/CRpzGWZFcu). If someone is working on your game, helping them can be more fun than starting alone.

Games you can already play this way include 007: Nightfire, Amped 2, BLiNX 2, Burnout 3, Dead or Alive Xtreme Beach Volleyball, Def Jam: Fight for NY, Jet Set Radio Future, Kung Fu Chaos, Mortal Kombat: Deadly Alliance, SSX 3, SSX Tricky and StarCraft: Ghost.

## Check your game in two minutes

You need the game's `default.xbe`. [Step 2 of the next page](Recompile-Your-Game#step-2-put-the-games-files-in-it) shows how to get it from your disc image. Then, from the xboxrecomp folder:

```powershell
py -3 -m tools.xbe_parser ..\my-game\game\default.xbe
```

In the report, look for:

- **The size of `.text`.** That is the game's main code. `0x00200000` is 2 MB and `0x00400000` is 4 MB.
- **Kernel Imports.** Under about 150 is normal.
- **Libraries.** If you see names that start with `XONLINE`, the game has Xbox Live features. That's fine, as long as it also plays offline.

Want a rough idea of how many functions the game has? Divide the size of `.text` in bytes by 130.

## More about choosing

[Candidate Games](https://github.com/BearddOddity/xboxrecomp/blob/contribution/docs/technical/candidate-games.md) sorts example games by how hard they are likely to be, and has a longer checklist.

**Next:** [[Recompile Your Game]]
