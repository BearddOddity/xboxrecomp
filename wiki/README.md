# Wiki source

These files are the pages of the xboxrecomp GitHub Wiki. File name = page name (`Getting-Started.md` → "Getting Started"). `_Sidebar.md` and `_Footer.md` show on every page.

## Publish

1. Turn on the Wiki: repo **Settings → Features → Wikis**, then create any first page in the browser (GitHub only makes the wiki repo after that).
2. Clone it: `git clone https://github.com/<owner>/xboxrecomp.wiki.git`
3. Copy every `*.md` here **except this README** into it.
4. `git add -A && git commit -m "Wiki: initial pages" && git push`

## Keep it fresh

Wiki pages summarize the repo docs and link to them. When a doc changes, update the matching page here first, then re-copy.
