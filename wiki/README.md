# The Wiki and the website

One set of pages, shown in two places: the [GitHub Wiki](https://github.com/BearddOddity/xboxrecomp/wiki)
and the [website](https://bearddoddity.github.io/xboxrecomp/guide/#/Home). Both are made from this branch.

| Folder | What is in it |
|---|---|
| `wiki/v0.19.0/` | The pages for that release. The newest version is live in both places |
| `wiki/next/` | The draft for the next update. It is checked, but never published |
| `website/` | The rest of the website: home, games, contributors, license, and the reader that shows the pages |

## Change a page

1. Edit it in the newest version's folder. Is it also true for the next update? Then change `wiki/next/` too.
2. Check it, and have a look:

   ```
   py -3 wiki/wiki.py check
   py -3 wiki/wiki.py preview
   ```

3. Open a pull request to `contribution`. When it's merged, both places follow in a few minutes.

Don't edit the GitHub Wiki or the `gh-pages` branch directly. The next publish would stop there and tell you to
bring that change over to this folder first.

## Get the draft ready

Change `wiki/next/` in the same pull request as the code. The draft is compared with the files on this branch, so a
page can't name a tool, switch or document that isn't there. To see it as a website: `py -3 wiki/wiki.py preview draft`.

Three things aren't known yet, so the draft has stand-ins for them: `vNEXT` for the version, `vNEXT-NAME` for the
release's name and `vNEXT-MONTH` for its date.

## When the update is out

1. On GitHub, open **Actions**, then **Wiki and website**, then **Run workflow**.
2. Type the version, like `v0.20.0`, and run it.

It copies the draft to `wiki/v0.20.0/`, fills in the version, name and date, compares every page with that release, and
publishes it. Does a page name something that isn't in the release? Then nothing is published, and the run lists what to
fix in the draft.

- The GitHub Wiki shows the newest version. The website also keeps the older ones, in a menu above the page list. Delete a
  version's folder to drop it.
- `wiki/next/` is now the draft for the update after that. Its New in This Release page needs a fresh start.

## What gets checked

| Check | When | What it finds |
|---|---|---|
| `wiki.py check` | every pull request, and before publishing | links that go nowhere, and tools, options, switches or files that the version doesn't have |
| `wiki.py behind` | every day | a new release, a document or tool without a line on the Wiki, and changes made by hand in the published places |
| Wiki steps on Windows | pull requests that change a page | commands that don't work, or print something else than the page says |

The last one follows the pages like a reader, on a clean PC with two made-up games (`testgame.py`). Notes like
`<!-- file: play.cmd -->` in a page tell it what to do with the block below. `trypage.py` explains them.

## How the pages are written

They're for people who have never done this before. The documents in `docs/` have the technical detail, and the pages link to them.

- Say "you", keep sentences short, and explain a technical word where it first comes up. Don't talk down to anyone.
- Start with one bold sentence that says what the reader gets. Then `## Step 1: ...`, `## Step 2: ...`: what to do, what
  you should see, and what it means.
- Give whole commands that work when you paste them.
- Only describe what that version has.
- Never ask for game files, and never put any in a page or an example.
- A page's file name is its title. If you rename one, add the old name to `RENAMED` in `website/guide/app.js`.
- A new page also needs a line in `_Sidebar.md` and under "All pages" in `Home.md`.

`wiki/`, `website/` and their two workflows belong to this fork. Leave them out of pull requests to sp00nznet/xboxrecomp.
