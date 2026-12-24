"""Keeps the GitHub Wiki and the website in step with xboxrecomp. How it works: README.md.

    py -3 wiki/wiki.py check             Is everything on the pages true for its version?
    py -3 wiki/wiki.py behind            Has xboxrecomp moved on without the Wiki?
    py -3 wiki/wiki.py preview           See the website on your own PC. Add "draft" for the draft
    py -3 wiki/wiki.py release v0.20.0   That version is out: turn the draft into its pages
    py -3 wiki/wiki.py publish           Send the newest version to both places (GitHub runs this)

Python 3.10 or newer and Git. Nothing to install.
"""

import argparse
import functools
import hashlib
import http.server
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WEBSITE = ROOT / "website"
DRAFT = "next"

SDK_URL = "https://github.com/sp00nznet/xboxrecomp"
# Where a page's links to the technical docs go: the draft's to the branch the
# next update is built on, a released version's to its own tag.
DRAFT_DOCS = "https://github.com/BearddOddity/xboxrecomp/blob/contribution/"
DOCS = SDK_URL + "/blob/%s/"

WIKI_REPO = "https://github.com/BearddOddity/xboxrecomp.wiki.git"
SITE_REPO = "https://github.com/BearddOddity/xboxrecomp.git"
# What the first publish may replace: the last commit of each place before
# these files were its source.
FIRST = {"master": "a0234a93bb", "gh-pages": "5e799a0a9f"}
PUBLISHED = "Published-from: "


# ---------- Versions ----------

def number(version):
    return tuple(int(n) for n in re.findall(r"\d+", version))


def versions():
    """The released versions that have pages, newest first."""
    return sorted((p.name for p in HERE.glob("v[0-9]*") if p.is_dir()), key=number, reverse=True)


def newest_release():
    out = subprocess.run(["git", "ls-remote", "--tags", "--refs", SDK_URL + ".git", "v*"],
                         check=True, capture_output=True, text=True).stdout
    return max(re.findall(r"refs/tags/(v\d+(?:\.\d+)+)$", out, re.M), key=number)


@functools.cache
def sdk(version):
    """The folder with that version of xboxrecomp. The draft's is this one."""
    if version == DRAFT:
        return ROOT
    folder = Path(tempfile.gettempdir()) / ("xboxrecomp-" + version)
    if not (folder / "README.md").exists():
        shutil.rmtree(folder, ignore_errors=True)
        subprocess.run(["git", "clone", "-q", "--depth", "1", "-c", "advice.detachedHead=false",
                        "--branch", version, SDK_URL + ".git", str(folder)], check=True)
    return folder


def release_name(version):
    """('Out of Turn', 'December 2026'), from the README's "Current version" line."""
    readme = (sdk(version) / "README.md").read_text(encoding="utf-8")
    found = re.search(r'Current version: %s\b.*?"(.+?)".*?\((.+?)\)' % re.escape(version), readme)
    if not found:
        sys.exit("The README of %s has no \"Current version: %s\" line." % (version, version))
    return found.groups()


# ---------- Reading pages ----------

def pages(version):
    return {p.stem: p.read_text(encoding="utf-8") for p in sorted((HERE / version).glob("*.md"))}


def without_code(text):
    return re.sub(r"^( *)```.*?^\1```[ ]*$", "", text, flags=re.M | re.S)


def anchors(text):
    """The #names that GitHub gives a page's headings."""
    seen, names = {}, set(re.findall(r"""<a (?:id|name)=["']([^"']+)""", text))
    for heading in re.findall(r"^#{1,6}\s+(.+?)\s*#*$", without_code(text), re.M):
        heading = re.sub(r"!?\[([^\]]*)\]\([^)]*\)", r"\1", heading)
        name = re.sub(r"[^\w\- ]", "", heading.lower().replace("`", "")).strip().replace(" ", "-")
        if re.search(r"(^|\W)_[^_]+_(\W|$)", heading):      # _italic_ marks are not part of it
            name = re.sub(r"(^|-)_|_(-|$)", r"\1\2", name)
        n = seen[name] = seen.get(name, -1) + 1
        names.add("%s-%d" % (name, n) if n else name)
    return names


def slug(title):
    return re.sub(r"\s+", "-", title.strip().replace("?", ""))


# ---------- Checking ----------

def check_version(version):
    """Everything on this version's pages that isn't true for its xboxrecomp."""
    here, found = pages(version), []
    folder = sdk(version)

    def wrong(page, problem):
        found.append("wiki/%s/%s.md: %s" % (version, page, problem))

    for needed in ("Home", "_Sidebar", "_Footer"):
        if needed not in here:
            wrong(needed, "this page is missing")
            return found
    in_menu = re.findall(r"^- \[\[(.+?)\]\]", here["_Sidebar"], re.M)
    in_index = re.findall(r"^- \[\[(.+?)\]\]:", here["Home"].partition("\n## All pages")[2], re.M)
    for title in in_menu[1:]:
        if title not in in_index:
            wrong("Home", "\"All pages\" doesn't list [[%s]]" % title)
    for page in here:
        if not re.fullmatch(r"[\w-]+", page):
            wrong(page, "use only letters, numbers and hyphens in a page's name")
        if not page.startswith("_") and page not in map(slug, in_menu):
            wrong("_Sidebar", "the menu doesn't list %s" % page)

    source = functools.cache(lambda where: "".join(
        p.read_text(encoding="utf-8", errors="replace")
        for top in where for p in (folder / top).rglob("*") if p.suffix in (".c", ".h", ".py", ".md", ".in")))
    for page, text in here.items():
        prose = without_code(text)
        links = [(slug(b or a), None) for a, b in re.findall(r"\[\[([^\]|]+)(?:\|([^\]]+))?\]\]", text)]
        links += [(to or page, anchor or None)
                  for to, anchor in re.findall(r"\]\(([\w-]*)(?:#([\w-]+))?\)", prose)]
        for to, anchor in links:
            if to not in here:
                wrong(page, "links to %s, which isn't a page" % to)
            elif anchor and anchor not in anchors(here[to]):
                wrong(page, "links to %s#%s, but no heading there has that name" % (to, anchor))

        docs = DRAFT_DOCS if version == DRAFT else DOCS % version
        for link in re.findall(r"https://github\.com/(?:sp00nznet|BearddOddity)/xboxrecomp/(?:blob|tree)/[^\s)>\"]+", text):
            path, _, anchor = link.removeprefix(docs).partition("#")
            if not link.startswith(docs):
                wrong(page, "%s doesn't point to %s" % (link, docs))
            elif not (folder / path).exists():
                wrong(page, "links to %s, which this version doesn't have" % path)
            elif anchor and anchor != "vNEXT-ANCHOR" and anchor not in anchors(
                    (folder / path).read_text(encoding="utf-8")):
                wrong(page, "links to %s#%s, but no heading there has that name" % (path, anchor))

        for switch in sorted(set(re.findall(r"\bRECOMP_[A-Z0-9_]+\b", text))):
            if not re.search(r"\b%s\b" % switch, source(("docs", "src", "templates", "tools"))):
                wrong(page, "names %s, which this version doesn't have" % switch)
        for name in sorted(set(re.findall(r"\bxbox_\w+(?=\()", text))):
            if not re.search(r"\b%s\b" % name, source(("src",))):
                wrong(page, "names %s, which this version doesn't have" % name)
        # tools/doctor.py, tools\conformance, tools.disasm and "py -3 start.py", but not what the reader makes.
        for name in sorted(set(re.findall(r"\b(?:tools|templates)[/\\][\w./\\-]*\w|\btools(?:\.[a-z_]\w*)+|(?<=py -3 )\w+\.py", text))):
            path = name.replace("\\", "/") if re.search(r"[/\\]|\.py$", name) else name.replace(".", "/")
            made_later = "/output" in path or re.search(r"notepad \S*\b%s" % re.escape(name), text)
            places = (folder / path, folder / (path + ".py"), folder / "templates" / "new-game" / path)
            if not made_later and not any(place.exists() for place in places):
                wrong(page, "names %s, which this version doesn't have" % name)
        for tool, rest in re.findall(r"-m tools\.(\w+)[ ]?([^\n`]*)", text):
            where = folder / "tools" / tool
            files = where.rglob("*.py") if where.is_dir() else [where.with_suffix(".py")]
            code = "".join(p.read_text(encoding="utf-8") for p in files if p.exists())
            for option in re.findall(r"(?<!\S)--[a-z][\w-]*", rest):
                if code and option != "--help" and '"%s"' % option not in code:
                    wrong(page, "uses tools.%s with %s, which this version doesn't know" % (tool, option))
        if version != DRAFT:
            for other in sorted(set(re.findall(r"(?:--branch|checkout) (v\d[\w.]*)", text)) - {version}):
                wrong(page, "gets %s instead of %s" % (other, version))
            if "vNEXT" in text:
                wrong(page, "still says vNEXT")
    return found


def not_covered(version):
    """Docs and tools that this version has and its pages don't mention."""
    folder, here, found = sdk(version), pages(version), []
    docs = [folder / "NOTICE", *folder.glob("*.md")]
    for top in ("docs", "src", "tools"):
        docs += (folder / top).rglob("*.md")
    listed = here.get("Every-Doc-in-Plain-Words", "")
    for path in sorted(p.relative_to(folder).as_posix() for p in docs):
        if not re.search(r"/%s[)#]" % re.escape(path), listed):
            found.append("wiki/%s/Every-Doc-in-Plain-Words.md: add a line for %s" % (version, path))
    tools = [p.parent.name for p in folder.glob("tools/*/__main__.py")]
    tools += [p.stem for p in folder.glob("tools/*.py")
              if not p.stem.startswith(("_", "test_")) and "__main__" in p.read_text(encoding="utf-8")]
    for tool in sorted(tools):
        if not re.search(r"\btools[./]%s\b" % tool, here.get("What-Each-Tool-Does", "")):
            found.append("wiki/%s/What-Each-Tool-Does.md: add a line for tools.%s, or name it in the "
                         "\"left out\" note at the end" % (version, tool))
    return found


def check_website(site):
    """Links inside the finished website that go nowhere."""
    site = site.resolve()
    found, here = [], pages(versions()[0])
    old_names = (site / "guide" / "app.js").read_text(encoding="utf-8").partition("const RENAMED = {")[2].partition("};")[0]
    for old, new in re.findall(r"'([\w-]+)': '([\w-]+)'", old_names):
        if new not in here:
            found.append("website/guide/app.js: the old name %s leads to %s, which isn't on the Wiki" % (old, new))
    for page in sorted(site.rglob("*.html")):
        name = page.relative_to(site).as_posix()
        text = re.sub(r"<script\b.*?</script>", "", page.read_text(encoding="utf-8"), flags=re.S)
        for link in re.findall(r"""\b(?:href|src)=["']([^"'$]+)""", text):
            if re.match(r"[a-z]+:|//|#", link):
                continue
            path, _, anchor = link.partition("#")
            path = path.partition("?")[0]
            base = site if path.startswith("/xboxrecomp/") else page.parent
            target = (base / path.removeprefix("/xboxrecomp/")).resolve()
            if target.is_dir():
                target /= "index.html"
            if not target.exists():
                found.append("website/%s: links to %s, which doesn't exist" % (name, link))
            elif target.parent == site / "guide" and anchor.startswith("/"):
                to, _, heading = anchor[1:].partition("#")
                if to not in here or heading and heading not in anchors(here[to]):
                    found.append("website/%s: links to %s, which isn't on the Wiki" % (name, link))
    return found


def check():
    found = []
    for version in versions()[:1] + [DRAFT]:
        found += check_version(version)
    with tempfile.TemporaryDirectory() as out:
        build(Path(out))
        found += check_website(Path(out))
    return report(found, "Everything on the pages is true for its version, and every link works.")


def behind(places):
    """Has a newer release come out, is a doc or tool missing, or did somebody change the published pages?"""
    found, release, live = [], newest_release(), versions()[0]
    if number(release) > number(live):
        found.append("xboxrecomp %s is out, and the Wiki is still for %s.\n  Turn the draft into its pages: "
                     "Actions, \"Wiki and website\", Run workflow, and fill in %s." % (release, live, release))
    with tempfile.TemporaryDirectory() as tmp:
        found += [problem for *_, problem in update(places, tmp) if problem]
    return report(found + not_covered(live) + not_covered(DRAFT),
                  "The Wiki covers xboxrecomp %s, and the draft covers the next update." % live)


def report(found, fine):
    for problem in found:
        print("- " + problem)
    print("\n%d to fix." % len(found) if found else fine)
    return 1 if found else 0


# ---------- The website ----------

def build(out, draft=False):
    """The whole website: website/, plus the pages of every version in guide/pages/."""
    shutil.copytree(WEBSITE, out, dirs_exist_ok=True)
    # A changed style or script gets a new address, so browsers don't keep using the old one.
    for page in out.rglob("*.html"):
        text = page.read_text(encoding="utf-8")
        text = re.sub(r"([\w./-]+\.(?:css|js))\?v=dev", lambda m: "%s?v=%s" % (
            m[1], hashlib.sha256((page.parent / m[1]).read_bytes()).hexdigest()[:10]), text)
        page.write_text(text, encoding="utf-8", newline="\n")
    shown = [DRAFT] * draft + versions()
    for version in shown:
        shutil.copytree(HERE / version, out / "guide" / "pages" / version, dirs_exist_ok=True)
    (out / "guide" / "pages" / "versions.json").write_text(json.dumps(shown) + "\n", encoding="utf-8")


def preview(draft, port=8000):
    with tempfile.TemporaryDirectory() as out:
        build(Path(out) / "xboxrecomp", draft)
        handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=out)
        with http.server.ThreadingHTTPServer(("127.0.0.1", port), handler) as server:
            print("Open http://localhost:%d/xboxrecomp/%s\nPress Ctrl+C to stop."
                  % (port, "guide/" if draft else ""), flush=True)
            try:
                server.serve_forever()
            except KeyboardInterrupt:
                pass
    return 0


# ---------- A new release ----------

def release(version):
    """Copy the draft to a folder of its own, with that version's name, date and links."""
    if (HERE / version).exists():
        sys.exit("wiki/%s is there already." % version)
    if number(version) <= number(versions()[0]):
        sys.exit("%s isn't newer than %s." % (version, versions()[0]))
    name, month = release_name(version)
    readme = (sdk(version) / "README.md").read_text(encoding="utf-8")
    heading = re.search(r"^### (%s .*)$" % re.escape(version), readme, re.M)
    anchor = min(anchors("### " + heading.group(1))) if heading else ""
    shutil.copytree(HERE / DRAFT, HERE / version)
    for page in (HERE / version).glob("*.md"):
        text = page.read_text(encoding="utf-8")
        for old, new in ((DRAFT_DOCS, DOCS % version), ("vNEXT-NAME", name), ("vNEXT-MONTH", month),
                         ("vNEXT-ANCHOR", anchor), ("vNEXT", version)):
            text = text.replace(old, new)
        page.write_text(text, encoding="utf-8", newline="\n")
    print("Made wiki/%s from the draft: \"%s\", %s." % (version, name, month))
    if report(check_version(version) + not_covered(version), "Its pages match xboxrecomp %s." % version):
        print("Fix these in wiki/%s, delete wiki/%s, and run this again." % (DRAFT, version))
        return 1
    print("The draft is now for the update after this one. Rewrite its New-in-This-Release page when you know more.")
    return 0


# ---------- Publishing ----------

def git(folder, *args):
    done = subprocess.run(["git", "-C", str(folder), *args], capture_output=True, text=True, encoding="utf-8")
    if done.returncode:
        sys.exit("git %s failed: %s" % (args[0], done.stderr.strip()))
    return done.stdout.strip()


def update(places, tmp):
    """Put our pages over what is published now: (title, branch, folder, is it different, a change made by hand)."""
    found = []
    for title, repo, branch in places:
        folder = Path(tmp) / branch
        git(tmp, "clone", "-q", "--depth", "1", "--branch", branch, repo, str(folder))
        sha, last = git(folder, "rev-parse", "HEAD"), git(folder, "log", "-1", "--format=%B")
        for old in folder.iterdir():
            if old.name != ".git":
                shutil.rmtree(old) if old.is_dir() else old.unlink()
        if branch == "master":
            shutil.copytree(HERE / versions()[0], folder, dirs_exist_ok=True)
        else:
            build(folder)
        git(folder, "add", "-A")
        different, by_hand = bool(git(folder, "status", "--porcelain")), ""
        if different and PUBLISHED not in last and not sha.startswith(FIRST[branch]):
            by_hand = ("Somebody changed the %s by hand: \"%s\" (%.7s).\n  Copy that change into %s, then publish "
                       "with --overwrite (on GitHub: tick \"Replace changes made by hand\")." % (
                           title, last.splitlines()[0], sha,
                           "wiki/%s" % versions()[0] if branch == "master" else "website/ or wiki/%s" % versions()[0]))
        found.append((title, branch, folder, different, by_hand))
    return found


def publish(places, overwrite):
    """Send the newest version to the GitHub Wiki, and every version to the website."""
    source = git(ROOT, "rev-parse", "HEAD")
    with tempfile.TemporaryDirectory() as tmp:
        places = update(places, tmp)
        by_hand = [problem for *_, problem in places if problem]
        if by_hand and not overwrite:
            return report(by_hand, "")
        for title, branch, folder, different, _ in places:
            if different:
                git(folder, "commit", "-q", "-m", "Pages for xboxrecomp %s\n\n%s%s" % (versions()[0], PUBLISHED, source))
                git(folder, "push", "-q", "origin", branch)
            print("Published xboxrecomp %s to the %s." % (versions()[0], title) if different
                  else "The %s is up to date." % title)
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("do", choices=("check", "behind", "preview", "release", "publish"))
    ap.add_argument("what", nargs="?", default="", help="release: the version. preview: draft")
    ap.add_argument("--wiki", default=WIKI_REPO, help=argparse.SUPPRESS)
    ap.add_argument("--site", default=SITE_REPO, help=argparse.SUPPRESS)
    ap.add_argument("--overwrite", action="store_true", help="publish: replace changes that were made by hand")
    args = ap.parse_args()
    places = (("GitHub Wiki", args.wiki, "master"), ("website", args.site, "gh-pages"))
    if args.do == "release":
        if not re.fullmatch(r"v\d+(\.\d+)+", args.what):
            ap.error("release needs a version, like v0.20.0")
        return release(args.what)
    if args.do == "preview":
        return preview(args.what == "draft")
    if args.do == "publish":
        return publish(places, args.overwrite)
    return check() if args.do == "check" else behind(places)


if __name__ == "__main__":
    os.environ.setdefault("GIT_TERMINAL_PROMPT", "0")
    sys.exit(main())
