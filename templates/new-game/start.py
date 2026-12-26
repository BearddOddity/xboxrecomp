"""Start this game: get the SDK, fill the project in, then lift, build and probe.

    py -3 start.py --game-dir "D:/games/My Game"        Windows
    python3 start.py --game-dir ~/games/my-game         Linux, macOS

--game-dir is the folder with your own copy of the game (default.xbe and its
data). Leave it out and game/ is used when it holds a default.xbe; otherwise
you are asked. Every way of making a game repo ends in this one command
(xboxrecomp's docs/GAME_REPO_WORKFLOW.md), and running it again is safe: it
never overwrites a file you edited. It runs, in order:

  1. find xboxrecomp (the SDK): the xboxrecomp/ submodule, an xboxrecomp/
     clone, or a ../xboxrecomp clone. With none of them it clones the SDK into
     xboxrecomp/, which git ignores here, and game.toml's [toolkit] records
     the commit, so another PC gets the same SDK.
  2. tools.setup_check: is this PC ready? Stops with the fixes if not. The one
     Python package the tools need, capstone, start.py gets itself when it is
     missing: into .venv in the SDK's folder, not into your Python.
  3. tools.new_game --xbe: fills in the entry point, names and recomp.env.
  4. tools.first_boot: lift, build, find the RECOMP_* switches the game needs.
     Options this script does not know go to it (--final-secs 300, ...).

    start.py --submodule [URL]   keep the SDK in this repo as the xboxrecomp/
                             submodule: URL is your fork, so fixes to the SDK
                             go to it. Give it once, on any run; a clone that
                             is there already becomes the submodule
    start.py --update        move the SDK to its newest commit, and stop

Rather do every step yourself? README.md, "By hand": no start.py needed.

Only the standard library is used: this runs before the SDK is there.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
OWN_SDK = os.path.join(HERE, "xboxrecomp")
GAME_TOML = os.path.join(HERE, "game.toml")
IGNORE_LINE = "/xboxrecomp/"      # tools.new_game --fork takes this line out again

# The SDK a project with no [toolkit] in its game.toml gets. It is sp00nznet's
# xboxrecomp; this fork of it has tools.setup_check and tools.first_boot, which
# the original does not have yet. Once it does, point these two lines at it.
SDK_URL = "https://github.com/BearddOddity/xboxrecomp.git"
SDK_BRANCH = "contribution"

_TOOLKIT = re.compile(r"^[ \t]*\[toolkit\][^\n]*\n(?:(?![ \t]*\[).*\n?)*", re.M)


def git(*args, cwd=HERE, must=True):
    """git's output. When git fails, its own message stops the script; with
    must=False the answer is "" instead."""
    try:
        res = subprocess.run(["git", "-C", cwd, *args], stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, encoding="utf-8", errors="replace")
    except OSError as exc:
        sys.exit("git not found (%s): install it from git-scm.com" % exc)
    if res.returncode and must:
        sys.exit("git %s failed: %s" % (" ".join(args), res.stderr.strip()))
    return "" if res.returncode else res.stdout.strip()


def read(path):
    if not os.path.isfile(path):
        return ""
    with open(path, encoding="utf-8") as fh:
        return fh.read()


def toolkit_pin():
    """game.toml's [toolkit]: url, tag, commit, branch (the ones it has)."""
    # ponytail: a regex, because tomllib needs Python 3.11 and the SDK takes 3.10
    table = _TOOLKIT.search(read(GAME_TOML))
    rows = re.findall(r"""^[ \t]*(\w+)[ \t]*=[ \t]*("(?:[^"\\\n]|\\.)*"|'[^'\n]*')""",
                      table.group(0), re.M) if table else []
    return {key: json.loads(value) if value[0] == '"' else value[1:-1] for key, value in rows}


def is_submodule():
    return bool(re.search(r"^\s*path\s*=\s*xboxrecomp\s*$",
                          read(os.path.join(HERE, ".gitmodules")), re.M))


def submodule(key):
    """The xboxrecomp/ submodule's url or branch, as .gitmodules has it, or ""."""
    return git("config", "-f", ".gitmodules", "submodule.xboxrecomp." + key, must=False)


def bare(url):
    """url without the endings that make no difference, to compare two."""
    return re.sub(r"(\.git)?/*$", "", url).lower()


def is_clone():
    """xboxrecomp/ is a plain clone: not a submodule, nor files kept in this repo."""
    return os.path.isdir(os.path.join(OWN_SDK, ".git")) and not is_submodule()


def is_sdk(path):
    return os.path.isfile(os.path.join(path, "tools", "first_boot.py"))


def has_files(sdk):
    return os.path.isfile(os.path.join(sdk, "CMakeLists.txt"))


def ignore(line, why):
    """Add line to .gitignore, once."""
    path = os.path.join(HERE, ".gitignore")
    text = read(path)
    if line not in text.splitlines():
        with open(path, "a", encoding="utf-8") as fh:
            fh.write("%s\n# %s\n%s\n" % ("" if not text or text.endswith("\n") else "\n", why, line))


def ignore_clone():
    """Keep the SDK clone out of this repo: git would commit it as a broken link."""
    ignore(IGNORE_LINE, "The SDK clone (start.py gets it again, at game.toml's commit)")


def clone_sdk(fork=""):
    """The SDK in xboxrecomp/, at game.toml's pin. With no pin: the newest
    SDK_BRANCH, or a fork's default branch when that one has the tools."""
    pin = toolkit_pin()
    url = pin.get("url") or fork or SDK_URL
    at = pin.get("commit") or pin.get("tag") or pin.get("branch")
    print("getting the SDK: %s -> xboxrecomp/" % url)
    ignore_clone()
    # Not "git clone": these also go on with a clone that was stopped halfway.
    git("init", "-q", OWN_SDK)
    git("config", "--replace-all", "remote.origin.url", url, cwd=OWN_SDK)
    git("config", "--replace-all", "remote.origin.fetch", "+refs/heads/*:refs/remotes/origin/*",
        cwd=OWN_SDK)
    git("fetch", "-q", "--force", "--prune", "--tags", "origin", cwd=OWN_SDK)
    git("remote", "set-head", "origin", "--auto", cwd=OWN_SDK, must=False)

    def has_tools(branch):
        return git("ls-tree", "--name-only", branch, "tools/first_boot.py", cwd=OWN_SDK, must=False)
    if not at and fork and has_tools("origin/HEAD"):
        at = git("rev-parse", "--abbrev-ref", "origin/HEAD", cwd=OWN_SDK)[len("origin/"):]
    elif not at and fork and not has_tools("origin/" + SDK_BRANCH):
        sys.exit("%s does not have the tools start.py runs.\n"
                 "It is a fork of the original xboxrecomp, which has none of them yet. Give it the\n"
                 "branch that does, then run the same command again:\n"
                 "  git -C xboxrecomp fetch %s %s\n"
                 "  git -C xboxrecomp push origin FETCH_HEAD:refs/heads/%s"
                 % (fork, SDK_URL, SDK_BRANCH, SDK_BRANCH))
    git("checkout", "-q", at or SDK_BRANCH, cwd=OWN_SDK)
    git("checkout-index", "-a", "-q", cwd=OWN_SDK, must=False)     # files somebody deleted


def get_submodule():
    """Fill xboxrecomp/ in: "git clone" leaves a submodule empty, and in a zip of
    this repo nothing says which commit it was at."""
    if has_files(OWN_SDK):
        return
    print("getting the SDK: the xboxrecomp/ submodule")
    if git("ls-files", "xboxrecomp"):
        git("submodule", "update", "--init", "xboxrecomp")
        return
    url, branch = submodule("url"), submodule("branch")
    branch = ["-b", branch] if branch else []
    git("clone", "-q", *branch, url, OWN_SDK)
    git("submodule", "add", "-q", *branch, url, "xboxrecomp")
    print("note: a zip does not say which SDK commit this game was built with. This is the newest.")


def note_pin(sdk):
    """Say so when this clone is not at game.toml's pin. It may be on purpose."""
    pin = toolkit_pin()
    want = pin.get("commit") or pin.get("tag")
    if not want or not os.path.exists(os.path.join(sdk, ".git")):
        return
    have = git("rev-parse", "HEAD", cwd=sdk)
    if have != git("rev-parse", "-q", "--verify", want + "^{commit}", cwd=sdk, must=False):
        name = os.path.relpath(sdk, HERE)
        print("note: %s is at %.9s, game.toml pins %s. To use that one:\n"
              "  git -C %s fetch --tags\n"
              "  git -C %s checkout %s" % (name, have, want, name, name, want))


def find_sdk(fork=""):
    """The SDK folder, in the order the project's CMakeLists.txt looks. One that
    is to be the submodule has to be in xboxrecomp/, so ../xboxrecomp is passed over."""
    beside = os.path.join(os.path.dirname(HERE), "xboxrecomp")
    if is_submodule():
        get_submodule()
    elif has_files(OWN_SDK):
        if is_clone():
            note_pin(OWN_SDK)
    elif is_sdk(beside) and not fork and not is_clone():
        note_pin(beside)
        return beside
    else:
        clone_sdk(fork)
    return OWN_SDK


def update_sdk():
    """Move the SDK to the newest commit of its branch. Fast-forward only, from
    wherever HEAD is, so commits of your own are never dropped."""
    pin, sub = toolkit_pin(), is_submodule()
    if not sub and not is_clone():
        sys.exit("no SDK clone in xboxrecomp/ to update. A ../xboxrecomp clone is yours: git pull there.")
    if not sub and pin.get("tag"):
        sys.exit("game.toml pins the release %s. To move, change its tag (and commit, if it has one),\n"
                 "then run start.py: it says how to get that one." % pin["tag"])
    if not has_files(OWN_SDK):
        find_sdk()
    git("fetch", "-q", "origin", cwd=OWN_SDK)
    git("remote", "set-head", "origin", "--auto", cwd=OWN_SDK, must=False)
    branch = submodule("branch") or "HEAD" if sub else pin.get("branch") or SDK_BRANCH
    new = git("rev-parse", "--abbrev-ref", "origin/" + branch, cwd=OWN_SDK)
    if (git("rev-list", "-1", "HEAD.." + new, cwd=OWN_SDK)
            and git("rev-list", "-1", new + "..HEAD", cwd=OWN_SDK)):
        sys.exit("xboxrecomp/ has commits of its own, so it was left as it is. To put the new ones in too:\n"
                 "  git -C xboxrecomp merge %s" % new)
    git("merge", "-q", "--ff-only", new, cwd=OWN_SDK)
    now = git("log", "-1", "--format=%h %s", cwd=OWN_SDK)
    if sub:
        print("submodule now at %s; commit it: git commit -m \"Update SDK\" xboxrecomp" % now)
        return
    head = git("rev-parse", "HEAD", cwd=OWN_SDK)
    text = read(GAME_TOML)
    changed = _TOOLKIT.sub(lambda m: re.sub(r"""^([ \t]*commit[ \t]*=[ \t]*)("[^"\n]*"|'[^'\n]*')""",
                                            r'\g<1>"%s"' % head, m.group(0), flags=re.M), text)
    if changed != text:
        with open(GAME_TOML, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(changed)
    print("SDK now at %s%s" % (now, "; commit game.toml" if changed != text else ""))


def sdk_python(sdk):
    """The Python for the SDK's tools: this one, or one of its own in the SDK's
    .venv when this one has no capstone. Many Linux and macOS Pythons refuse a
    plain pip install, so nothing is installed into yours, on any system."""
    if importlib.util.find_spec("capstone") or sys.version_info < (3, 10):
        return sys.executable       # one too old is for setup_check to report
    venv = os.path.join(sdk, ".venv")
    exe = os.path.join(venv, *(("Scripts", "python.exe") if os.name == "nt" else ("bin", "python3")))

    def runs(code):
        try:
            return subprocess.run([exe, "-c", code], stderr=subprocess.DEVNULL).returncode == 0
        except OSError:
            return False
    if runs("import capstone"):
        return exe
    print("getting capstone, the disassembler the tools use -> %s" % venv)
    if not runs(""):                # none yet, or its Python has been removed
        made = subprocess.call([sys.executable, "-m", "venv", "--clear", venv]) == 0
    else:                           # Debian without python3-venv leaves one that has no pip
        made = runs("import pip") or subprocess.call([exe, "-m", "ensurepip"]) == 0
    if not made:
        return sys.executable       # setup_check names what is missing
    subprocess.call([exe, "-m", "pip", "install", "-q", "--disable-pip-version-check", "capstone"])
    return exe


def xbe_in(folder):
    """The default.xbe in folder, or "". Extractors write Default.xbe and
    DEFAULT.XBE too, which Linux keeps apart."""
    for name in sorted(os.listdir(folder)) if os.path.isdir(folder) else []:
        if name.lower() == "default.xbe":
            return os.path.join(folder, name)
    return ""


def game_folder(given):
    """The folder with default.xbe: --game-dir, game/, or the answer to a question."""
    path = given
    if not path and xbe_in(os.path.join(HERE, "game")):
        path = os.path.join(HERE, "game")
    if not path and sys.stdin.isatty():
        try:
            path = input("Folder with your game's default.xbe: ")
        except EOFError:        # Windows calls NUL a terminal
            pass
    # A folder dragged into the terminal arrives in quotes, or as My\ Game on macOS.
    path = path.strip().strip("\"'")
    if os.name != "nt" and not os.path.exists(os.path.expanduser(path)):
        path = re.sub(r"\\(.)", r"\1", path)
    path = os.path.abspath(os.path.expanduser(path)) if path else ""
    if os.path.basename(path).lower() == "default.xbe":
        path = os.path.dirname(path)
    if not path or not xbe_in(path):
        sys.exit("no default.xbe in %s: pass --game-dir with the folder your game was\n"
                 "extracted to, or put the files in game/ here (git ignores it)"
                 % (path or "game/"))
    return path


def keep_out_of_git(game):
    """Stop when "git add -A" would put the game in this repo."""
    def seen():         # 1: inside this repo and not ignored. 128: outside it, as it should be.
        return subprocess.run(["git", "-C", HERE, "check-ignore", "-q", game],
                              stderr=subprocess.DEVNULL).returncode == 1
    own = game == os.path.join(HERE, "game")
    if own and seen():  # a .gitignore that is not the template's, or game is a link
        ignore("/game", "Your copy of the game")
    if own and seen():
        sys.exit("git keeps your game files in this repo already. Take them out of it (they stay on\n"
                 "your PC), and do not push before you did:\n"
                 "  git rm -r -q --cached game\n"
                 "  git commit -m \"Take the game files out\"")
    if seen():
        sys.exit("%s is inside this repo, so \"git add -A\" would commit your game files.\n"
                 "Move them to game/ here (git ignores it) or out of the repo." % game)


def tool(python, sdk, name, *args):
    cmd = [python, "-m", "tools." + name, *args]
    paths = os.pathsep.join(filter(None, [sdk, os.environ.get("PYTHONPATH")]))
    # A Japanese title, printed to a file on a Windows PC that writes in Western
    # letters: \u30b2 in its place, where Python would stop with an error.
    env = {"PYTHONIOENCODING": ":backslashreplace", **os.environ, "PYTHONPATH": paths}
    return subprocess.call(cmd, cwd=sdk, env=env) == 0


def last_picture():
    """The newest round's picture, as a path from this folder, or ""."""
    for n in range(99, 0, -1):
        path = os.path.join("first_boot", "round%d" % n, "logs", "best_frame.bmp")
        if os.path.isfile(os.path.join(HERE, path)):
            return path
    return ""


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, allow_abbrev=False,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game-dir", default="", help="the folder with your default.xbe")
    ap.add_argument("--submodule", nargs="?", const=True, default="", metavar="URL",
                    help="keep the SDK as the xboxrecomp/ submodule, from your fork's URL")
    ap.add_argument("--update", action="store_true", help="move the SDK to its newest commit")
    args, extra = ap.parse_known_args(argv)
    sys.stdout.reconfigure(line_buffering=True, errors="backslashreplace")
    root = os.path.dirname(os.path.dirname(HERE))
    if HERE == os.path.join(root, "templates", "new-game") and is_sdk(root):
        sys.exit("This is the template in xboxrecomp itself, which every new game is copied from.\n"
                 "Copy this folder to a place outside xboxrecomp, and run start.py there.")
    if args.update:
        update_sdk()
        return 0
    game = game_folder(args.game_dir)
    xbe = xbe_in(game)
    git("--version")           # git missing: say so before anything else
    if subprocess.run(["git", "-C", HERE, "rev-parse"], stderr=subprocess.DEVNULL).returncode:
        git("init", "-q")      # a downloaded zip or a plain copy
    keep_out_of_git(game)
    fork = SDK_URL if args.submodule is True else args.submodule
    if is_submodule():
        now = submodule("url")
        if fork and args.submodule is not True and now and bare(fork) != bare(now):
            sys.exit("xboxrecomp/ is a submodule already, from %s.\n"
                     "To get it from yours, do this, then run start.py without --submodule:\n"
                     "  git submodule set-url xboxrecomp %s" % (now, fork))
        fork = ""
    sdk = find_sdk(fork)
    print("SDK: %s" % sdk)
    if not is_sdk(sdk):
        sys.exit("It has no tools/first_boot.py, so it is too old for this project.\n" + (
            "Try: start.py --update\n"
            "Still too old? Then it comes from the original xboxrecomp, which does not have that\n"
            "yet. The branch %s of %s does." % (SDK_BRANCH, SDK_URL)
            if is_submodule() or is_clone() else
            "Put a newer one there. Or delete that folder, and start.py gets one."))
    if is_clone():             # the submodule-to-be too, until it is one
        ignore_clone()
    python = sdk_python(sdk)
    if not tool(python, sdk, "setup_check", "--xbe", xbe, "--log", ""):
        print("Commands in the Fix lines run from %s.\n"
              "Then run the same start.py command again." % sdk)
        return 1
    fill = [HERE, "--xbe", xbe]
    if fork:                   # the submodule is the pin: no [toolkit] needed
        fill += ["--fork", fork]
    elif is_clone() and not os.path.exists(GAME_TOML):
        url = git("remote", "get-url", "origin", cwd=sdk, must=False)
        branch = git("rev-parse", "--abbrev-ref", "HEAD", cwd=sdk)
        if url:                # not the password some people have in it: this goes to GitHub
            fill += ["--toml", "--toolkit-url", re.sub(r"^(https?://)[^/@]*@", r"\1", url),
                     "--toolkit-branch", SDK_BRANCH if branch == "HEAD" else branch,
                     "--toolkit-commit", git("rev-parse", "HEAD", cwd=sdk)]
    if not (tool(python, sdk, "new_game", *fill)
            and tool(python, sdk, "first_boot", HERE, "--game-dir", game, *extra)):
        return 1
    picture = last_picture()
    print("Done. The switches this game needs are in recomp.env.\n%s\n"
          "To save your project:\n  git add -A\n  git commit -m \"First boot\"%s"
          % ("The last picture it drew is " + picture if picture else
             "It drew no picture yet. The last lines above say how far it got.",
             "\n  git push" if git("remote") else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
