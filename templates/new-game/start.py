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

_TOOLKIT = re.compile(r"^\[toolkit\][^\n]*\n(?:(?!\[).*\n?)*", re.M)


def git(*args, cwd=HERE):
    """git's output; stops the script with git's own message when it fails."""
    try:
        res = subprocess.run(["git", "-C", cwd, *args], stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, text=True)
    except OSError as exc:
        sys.exit("git not found (%s): install it from git-scm.com" % exc)
    if res.returncode:
        sys.exit("git %s failed: %s" % (" ".join(args), res.stderr.strip()))
    return res.stdout.strip()


def read(path):
    if not os.path.isfile(path):
        return ""
    with open(path, encoding="utf-8") as fh:
        return fh.read()


def toolkit_pin():
    """game.toml's [toolkit]: url, tag, commit, branch (the ones it has)."""
    # ponytail: a regex, because tomllib needs Python 3.11 and the SDK takes 3.10
    table = _TOOLKIT.search(read(GAME_TOML))
    rows = re.findall(r'^(\w+)\s*=\s*("(?:[^"\\\n]|\\.)*")', table.group(0), re.M) if table else []
    return {key: json.loads(value) for key, value in rows}


def is_submodule():
    return bool(re.search(r"^\s*path\s*=\s*xboxrecomp\s*$",
                          read(os.path.join(HERE, ".gitmodules")), re.M))


def is_clone():
    """xboxrecomp/ is a plain clone: not a submodule, nor files kept in this repo."""
    return os.path.isdir(os.path.join(OWN_SDK, ".git")) and not is_submodule()


def is_sdk(path):
    return os.path.isfile(os.path.join(path, "tools", "first_boot.py"))


def clone_sdk(fork=""):
    """The SDK in xboxrecomp/, at game.toml's pin or the newest SDK_BRANCH. With
    no pin, a fork is cloned at its own default branch: it may have no SDK_BRANCH."""
    pin = toolkit_pin()
    if fork and not pin and not is_clone():
        print("getting the SDK: %s -> xboxrecomp/" % fork)
        git("clone", "-q", fork, OWN_SDK)
        return
    url = pin.get("url", SDK_URL)
    if not is_clone():      # a clone whose checkout failed: only that is tried again
        print("getting the SDK: %s -> xboxrecomp/" % url)
        git("clone", "-q", "--no-checkout", url, OWN_SDK)
    git("checkout", "-q", pin.get("commit") or pin.get("tag") or pin.get("branch") or SDK_BRANCH,
        cwd=OWN_SDK)


def ignore_clone():
    """Keep the SDK clone out of this repo: git would commit it as a broken link."""
    path = os.path.join(HERE, ".gitignore")
    text = read(path)
    if IGNORE_LINE not in text.splitlines():
        with open(path, "a", encoding="utf-8") as fh:
            fh.write("%s\n# The SDK clone (start.py gets it again, at game.toml's commit)\n%s\n"
                     % ("" if not text or text.endswith("\n") else "\n", IGNORE_LINE))


def find_sdk(fork=""):
    """The SDK folder, in the order the project's CMakeLists.txt looks. One that
    is to be the submodule has to be in xboxrecomp/, so ../xboxrecomp is passed over."""
    if is_submodule():
        if not os.path.isfile(os.path.join(OWN_SDK, "CMakeLists.txt")):
            print("getting the SDK: the xboxrecomp/ submodule")
            git("submodule", "update", "--init", "xboxrecomp")
        sdk = OWN_SDK
    elif os.path.isfile(os.path.join(OWN_SDK, "CMakeLists.txt")):
        sdk = OWN_SDK
        want = toolkit_pin().get("commit") if is_clone() else None
        have = git("rev-parse", "HEAD", cwd=OWN_SDK)
        if want and want != have:
            print("note: xboxrecomp/ is at %.9s, game.toml pins %.9s. To use the pin:\n"
                  "  git -C xboxrecomp fetch && git -C xboxrecomp checkout %s" % (have, want, want))
    else:
        sdk = os.path.join(os.path.dirname(HERE), "xboxrecomp")
        if fork or not is_sdk(sdk):
            clone_sdk(fork)
            sdk = OWN_SDK
    if not is_sdk(sdk):
        sys.exit("%s has no tools/first_boot.py: that SDK is too old for this project.\n"
                 "Try: start.py --update" % sdk)
    return sdk


def update_sdk():
    """Move the SDK to the newest commit of its branch; never drops local work."""
    if is_submodule():
        git("submodule", "update", "--init", "--remote", "xboxrecomp")
        print("submodule now at %s; commit it: git commit -m \"Update SDK\" xboxrecomp"
              % git("log", "-1", "--format=%h %s", cwd=OWN_SDK))
        return
    if not is_clone():
        sys.exit("no SDK clone in xboxrecomp/ to update. A ../xboxrecomp clone is yours: git pull there.")
    pin = toolkit_pin()
    branch = pin.get("branch") or ("" if pin.get("tag") else SDK_BRANCH)
    if not branch:
        sys.exit("game.toml pins the release %s: change that tag to move" % pin["tag"])
    git("fetch", "-q", "origin", cwd=OWN_SDK)
    # Fast-forward only, from wherever HEAD is: git refuses if it has own commits.
    git("merge", "-q", "--ff-only", "origin/" + branch, cwd=OWN_SDK)
    head = git("rev-parse", "HEAD", cwd=OWN_SDK)
    text = read(GAME_TOML)
    new = _TOOLKIT.sub(lambda m: re.sub(r'^commit\s*=\s*"[^"\n]*"', 'commit = "%s"' % head,
                                        m.group(0), flags=re.M), text)
    if new != text:
        with open(GAME_TOML, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(new)
    print("SDK now at %s" % git("log", "-1", "--format=%h %s", cwd=OWN_SDK))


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
        if subprocess.call([sys.executable, "-m", "venv", "--clear", venv]):
            return sys.executable   # setup_check names what is missing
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


def tool(python, sdk, name, *args):
    cmd = [python, "-m", "tools." + name, *args]
    return subprocess.call(cmd, cwd=sdk, env=dict(os.environ, PYTHONPATH=sdk)) == 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, allow_abbrev=False,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game-dir", default="", help="the folder with your default.xbe")
    ap.add_argument("--submodule", nargs="?", const=SDK_URL, default="", metavar="URL",
                    help="keep the SDK as the xboxrecomp/ submodule, from your fork's URL")
    ap.add_argument("--update", action="store_true", help="move the SDK to its newest commit")
    args, extra = ap.parse_known_args(argv)
    sys.stdout.reconfigure(line_buffering=True)
    if args.update:
        update_sdk()
        return 0
    game = game_folder(args.game_dir)
    xbe = xbe_in(game)
    git("--version")           # git missing: say so before anything else
    if subprocess.run(["git", "-C", HERE, "rev-parse"], stderr=subprocess.DEVNULL).returncode:
        git("init", "-q")      # a downloaded zip or a plain copy
    # 1: inside this repo and not ignored. 128: outside it, as it should be.
    if subprocess.run(["git", "-C", HERE, "check-ignore", "-q", game],
                      stderr=subprocess.DEVNULL).returncode == 1:
        sys.exit("%s is inside this repo, so \"git add -A\" would commit your game files.\n"
                 "Move them to game/ here (git ignores it) or out of the repo." % game)
    fork = "" if is_submodule() else args.submodule
    sdk = find_sdk(fork)
    print("SDK: %s" % sdk)
    if is_clone() and not fork:
        ignore_clone()
    python = sdk_python(sdk)
    if not tool(python, sdk, "setup_check", "--xbe", xbe, "--log", ""):
        print("Commands in the Fix lines run from %s. Then run start.py again." % sdk)
        return 1
    fill = [HERE, "--xbe", xbe]
    if fork:                   # the submodule is the pin: no [toolkit] needed
        fill += ["--fork", fork]
    elif is_clone() and not os.path.exists(GAME_TOML):
        branch = git("rev-parse", "--abbrev-ref", "HEAD", cwd=sdk)
        fill += ["--toml", "--toolkit-url", git("remote", "get-url", "origin", cwd=sdk),
                 "--toolkit-branch", SDK_BRANCH if branch == "HEAD" else branch,
                 "--toolkit-commit", git("rev-parse", "HEAD", cwd=sdk)]
    if not (tool(python, sdk, "new_game", *fill)
            and tool(python, sdk, "first_boot", HERE, "--game-dir", game, *extra)):
        return 1
    print("Done. The last picture is first_boot/round<N>/logs/best_frame.bmp, the switches\n"
          "are in recomp.env. Save it: git add -A && git commit -m \"First boot\" && git push")
    return 0


if __name__ == "__main__":
    sys.exit(main())
