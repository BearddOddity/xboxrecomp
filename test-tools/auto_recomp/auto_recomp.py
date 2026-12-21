"""auto_recomp: one game folder in, a locked recomp.env and a report out. No AI.

TEST TOOL. Not part of the SDK and not for upstream.

It only drives the SDK's own tools, in the order a person would:

  0. tools.setup_check  is this PC ready (cmake, compiler, Python modules,
                        the XBE readable)? Stops here if not.
  1. tools.new_game     fresh project from templates/new-game (every switch
                        off but the window). An existing project is reused,
                        so a second run picks up where the first stopped.
  2. seed               a generic test pad (Start, then A, every 4 s from 45 s
                        on), so the probe's long runs can get past a "press
                        Start" screen and its late pass tries RECOMP_USB
  3. tools.first_boot   lift, build, tools.env_probe --lock, seed_from_log,
                        round after round
  4. spin               when the last run did not end on a lit, moving screen:
                        tools.env_probe again on the built exe, up a ladder of
                        longer runs, more passes and more branches. After a
                        rung, functions its runs found missing are seeded, and
                        a seed or a newly locked RECOMP_GUEST_LOCK (the lift
                        changes with it) sends it back to first_boot to
                        re-lift before the next rung.
  5. export             recomp.env, config/seed_functions.json, slow_chunks.txt
                        (chunks build_watch builds at /Od), the best frame
                        and a report, committed on a new auto-recomp/<date>
                        branch of the game repo (never main; the repo's own
                        checkout is not touched: a git worktree does it).
                        --push pushes that branch.

The verdict comes from the probe's numbers, not from a look at the picture:
  running   the last full run lived to its end, did not crash or freeze,
            and its last frame is lit
  froze     it drew, then its frames stopped
  black     it lived, but its last frame is black or nothing was drawn
  exited    the title quit or rebooted early ([EXIT] line)
  crash     the last run crashed
  no-run    the probe never ran the game
  no-build  no exe came out of the build
  responds  running, and after the test pad's first press the title opened
            files it had not opened before (at least RESPONDS_FILES): the
            presses took it somewhere, a menu, a garage, a level
"running" means a screen that keeps drawing: a title screen, an attract loop
or a menu. Only a look at best_frame.png says which, and only playing says
"playable". --goal title (default) stops at running; --goal play climbs the
ladder until the presses get a response.

Run it from anywhere (Windows: py -3, Linux: python3):

    py -3 auto_recomp.py --game-dir "D:/games/My Game"
    py -3 auto_recomp.py --game-dir "D:/games/My Game" --repo "D:/repos/my-game-recomp"
    py -3 auto_recomp.py --game-dir "D:/games"      (a folder of games: pick one)
    py -3 auto_recomp.py                            (asks)

One game per run, one run at a time per SDK checkout: the SDK's analysis tools
write into its own tools/*/output folders, so a lock file there stops a second
run. RECOMP_* variables in the shell are not passed to the game (they would
skew every probe run without showing in recomp.env); --run-env KEY=VALUE
passes one on purpose (a host-side switch such as RECOMP_HID), never locked.

Exit code: 0 goal reached, 3 not reached, 2 bad input or PC not ready.
"""

from __future__ import annotations

import argparse
import datetime
import glob
import json
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))

# Spin ladder after first_boot: (label, env_probe args). Each rung starts from
# the recomp.env the rungs before locked, so only what is still missing is tried.
LADDER = [
    ("long", ["--secs", "45", "--final-secs", "300", "--passes", "3", "--branches", "2"]),
    ("slow-loader", ["--secs", "90", "--final-secs", "420", "--passes", "3", "--branches", "3"]),
]
RELIFTS = 2           # most trips back to first_boot from the ladder

EXPORT_DIR = "auto_recomp"
MARKER = ".made_by_auto_recomp"
LOCK = ".auto_recomp.lock"

_METRICS = re.compile(r"alive (\d+) files (\d+) lit (\d+) flips (\d+) threads (\d+)"
                      r"( CRASH)?( FROZE)?( \(exit: [^)]*\))?")
_ENV_LINE = re.compile(r"^\s*(RECOMP_[A-Za-z0-9_]+)\s*=\s*(\S.*?)\s*$")
_FINAL = re.compile(r"^final run, ([0-9.]+)s:")

VERDICTS = ("no-build", "no-run", "crash", "exited", "black", "froze", "running", "responds")
GOALS = {"title": "running", "play": "responds"}
RESPONDS_FILES = 3    # new files after the first press for "responds" (noise: 1-2)
_PAD_STEP = re.compile(r"PAD: t=\d+ ms step \d+")
_FILE_OK = re.compile(r"\[FILE\] (.+?) \(disp \d+ opts .*?-> 0x00000000\s*$", re.M)
_KEPT_LOG = re.compile(r"^The kept set's own run: ([^,]+),")
RANK = {v: i for i, v in enumerate(VERDICTS)}


# ---------------------------------------------------------------- reading

def slug_of(name):
    s = re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-")
    return s or "game"


def last_metrics(probe_text):
    """The numbers of the last run env_probe reported for a whole set of
    switches (the final run, or the kept set's own run after the late or the
    speed pass), with the run's length: a dict, or None when there is none."""
    found, length = None, None
    for line in probe_text.splitlines():
        k = _KEPT_LOG.match(line)
        f = _FINAL.match(line)
        if f:
            length = float(f.group(1))
        if not line.startswith(("final run", "The kept set's own run")):
            continue
        m = _METRICS.search(line)
        if m:
            found = dict(zip(("alive", "files", "lit", "flips", "threads"),
                             (int(g) for g in m.groups()[:5])),
                         crashed=bool(m.group(6)), froze=bool(m.group(7)),
                         exit=(m.group(8) or "").strip(" ()").replace("exit: ", ""),
                         secs=length, log=k.group(1).strip() if k else "final.log")
            fps = re.search(r", ([0-9.]+) fps\s*$", line)
            found["fps"] = float(fps.group(1)) if fps else None
    return found


def read_log_text(path):
    """A run log as text: UTF-8, or UTF-16 (a PowerShell redirect writes it)."""
    try:
        with open(path, "rb") as f:
            d = f.read()
    except (OSError, TypeError):
        return ""
    if d[:2] in (b"\xff\xfe", b"\xfe\xff"):
        return d.decode("utf-16", errors="replace")
    odd = d[1:400:2]
    if odd and odd.count(0) > 0.4 * len(odd):        # UTF-16LE with no BOM
        return d.decode("utf-16-le", errors="replace")
    return d.decode("utf-8", errors="replace")


def input_response(log_text):
    """(pad steps fired, files first opened after the first one) in a run
    log. The second is what the test pad's presses got the title into."""
    first = _PAD_STEP.search(log_text)
    steps = len(_PAD_STEP.findall(log_text))
    if not first:
        return 0, 0
    before = set(_FILE_OK.findall(log_text[:first.start()]))
    after = set(_FILE_OK.findall(log_text[first.start():]))
    return steps, len(after - before)


def verdict(m, response=None):
    """One word for how far the run in last_metrics() got (see the top);
    response is input_response() of its log."""
    if not m:
        return "no-run"
    if m["crashed"]:
        return "crash"
    if m["exit"] or (m.get("secs") and m["alive"] < 0.9 * m["secs"]):
        return "exited"
    if m["flips"] <= 0 or m["lit"] <= 5:
        return "black"
    if m["froze"]:
        return "froze"
    if response and response[1] >= RESPONDS_FILES:
        return "responds"
    return "running"


def env_switches(path):
    """RECOMP_* switches on in a recomp.env (a commented line is off)."""
    out = {}
    if os.path.isfile(path):
        with open(path, encoding="utf-8", errors="replace") as fh:
            for line in fh:
                m = _ENV_LINE.match(line)
                if m:
                    out[m.group(1)] = m.group(2)
    return out


def guest_lock_on(switches):
    """As tools.first_boot.lift_args reads it: a value starting with 1."""
    return switches.get("RECOMP_GUEST_LOCK", "").startswith("1")


def pad_seed(final_secs, start=45, every=4):
    """A generic test pad: Start, then A, in turn, every `every` seconds from
    `start` s after the title's first pad read until the end of the longest
    run. Gets past a "press Start" screen and on through the first menu
    picks; it names no game. One entry per line (RECOMP_PAD_SCRIPT=@file);
    the runtime holds 256 entries."""
    out, t, i = [], start, 0
    while t <= final_secs and len(out) < 250:
        out.append("%d:%s" % (t * 1000, "start" if i % 2 == 0 else "a"))
        t += every
        i += 1
    return "\n".join(out) + "\n"


def longest_run(first_final):
    return max([first_final] + [float(r[1][r[1].index("--final-secs") + 1]) for r in LADDER])


def run_env(base, sdk, extra):
    """The environment every step and game run gets: the shell's, minus its
    RECOMP_* (they would skew every probe run without showing in recomp.env),
    plus PYTHONPATH and the --run-env pairs."""
    env = {k: v for k, v in base.items() if not k.upper().startswith("RECOMP_")}
    env["PYTHONPATH"] = sdk
    env["PYTHONUNBUFFERED"] = "1"
    env["PYTHONIOENCODING"] = "utf-8"
    for kv in extra or ():
        k, _, v = kv.partition("=")
        env[k.strip()] = v.strip()
    return env


def games_in(folder):
    """Subfolders of folder holding a default.xbe (one level down), sorted."""
    out = []
    try:
        names = sorted(os.listdir(folder), key=str.lower)
    except OSError:
        return out
    for n in names:
        p = os.path.join(folder, n)
        if os.path.isfile(os.path.join(p, "default.xbe")):
            out.append(p)
    return out


def bmp_to_png(bmp, png):
    """An uncompressed 24/32-bit BMP as a PNG, standard library only. False
    when it can't read it."""
    try:
        with open(bmp, "rb") as f:
            d = f.read()
        if d[:2] != b"BM":
            return False
        off = struct.unpack_from("<I", d, 10)[0]
        w = struct.unpack_from("<i", d, 18)[0]
        hh = struct.unpack_from("<i", d, 22)[0]
        bpp = struct.unpack_from("<H", d, 28)[0]
        comp = struct.unpack_from("<I", d, 30)[0]
    except (OSError, struct.error):
        return False
    h = abs(hh)
    if bpp not in (24, 32) or comp not in (0, 3) or w <= 0 or h <= 0:
        return False
    bpx, row = bpp // 8, (w * (bpp // 8) + 3) & ~3
    if off + row * (h - 1) + w * bpx > len(d):
        return False
    raw = bytearray()
    for y in range(h):
        src = (h - 1 - y) if hh > 0 else y          # positive height: bottom-up
        line = d[off + src * row: off + src * row + w * bpx]
        raw.append(0)
        rgb = bytearray(w * 3)
        rgb[0::3] = line[2::bpx]
        rgb[1::3] = line[1::bpx]
        rgb[2::3] = line[0::bpx]
        raw += rgb

    def chunk(tag, data):
        c = tag + data
        return struct.pack(">I", len(data)) + c + struct.pack(">I", zlib.crc32(c) & 0xFFFFFFFF)

    with open(png, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n"
                + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(bytes(raw), 6))
                + chunk(b"IEND", b""))
    return True


# ---------------------------------------------------------------- running

class Log:
    def __init__(self):
        self.path, self.held = None, []

    def to(self, path):
        """Start writing to path, with what was said before it was known."""
        self.path = path
        with open(path, "a", encoding="utf-8") as fh:
            fh.writelines(m + "\n" for m in self.held)
        self.held = []

    def __call__(self, msg):
        print(msg, flush=True)
        if self.path:
            with open(self.path, "a", encoding="utf-8") as fh:
                fh.write(msg + "\n")
        else:
            self.held.append(msg)


def run(cmd, cwd, env, out_path, say):
    """Run cmd, its output shown and appended to out_path. Exit code (127
    when it could not start)."""
    say("$ " + " ".join('"%s"' % c if " " in c else c for c in cmd))
    with open(out_path, "a", encoding="utf-8") as fh:
        fh.write("\n$ %s\n" % " ".join(cmd))
        try:
            p = subprocess.Popen(cmd, cwd=cwd, env=env, stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT, text=True,
                                 encoding="utf-8", errors="replace")
        except OSError as exc:
            say("could not start: %s" % exc)
            return 127
        for line in p.stdout:
            sys.stdout.write(line)
            sys.stdout.flush()
            fh.write(line)
        return p.wait()


def read(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as fh:
            return fh.read()
    except (OSError, TypeError):
        return ""


def find_exe(proj):
    exe = (glob.glob(os.path.join(proj, "build", "Release", "*.exe"))
           or glob.glob(os.path.join(proj, "build", "*.exe")))
    return exe[0] if exe else None


def git(repo, *args, check=False):
    try:
        return subprocess.run(["git", "-C", repo] + list(args), check=check,
                              capture_output=True, text=True,
                              encoding="utf-8", errors="replace")
    except OSError as exc:
        return subprocess.CompletedProcess(args, 127, "", str(exc))


def is_git_root(path):
    """True when path is the top of a git work tree (not just inside one)."""
    r = git(path, "rev-parse", "--show-toplevel")
    return (r.returncode == 0
            and os.path.normcase(os.path.realpath(r.stdout.strip()))
            == os.path.normcase(os.path.realpath(path)))


def take_lock(sdk):
    path = os.path.join(sdk, LOCK)
    try:
        fd = os.open(path, os.O_CREAT | os.O_EXCL | os.O_WRONLY)
    except FileExistsError:
        return None
    with os.fdopen(fd, "w") as fh:
        fh.write("%d %s\n" % (os.getpid(), datetime.datetime.now().isoformat()))
    return path


# ---------------------------------------------------------------- one rung

def first_boot_rung(py, sdk, proj, game_dir, xbe, rounds, final_secs, env, out, say):
    """tools.first_boot; returns (exit code, metrics, frame, input response)
    of its last round."""
    before = len(read(out))
    code = run(py + ["tools.first_boot", proj, "--game-dir", game_dir, "--xbe", xbe,
                     "--rounds", str(rounds), "--final-secs", "%g" % final_secs],
               sdk, env, out, say)
    # The last round this call ran, from its own "round N" lines: an earlier
    # call may have left higher rounds on disk.
    ran = re.findall(r"^round (\d+)\s*$", read(out)[before:], re.M)
    probe = (os.path.join(proj, "first_boot", "round" + ran[-1], "probe.txt")
             if ran else None)
    if not probe or not os.path.isfile(probe):
        return code, None, None, (0, 0)
    logs = os.path.join(os.path.dirname(probe), "logs")
    m = last_metrics(read(probe))
    frame = os.path.join(logs, "best_frame.bmp")
    return code, m, frame if os.path.isfile(frame) else None, rung_response(m, logs)


def rung_response(m, logs):
    """input_response() of the run last_metrics() read, from its log."""
    if not m:
        return (0, 0)
    return input_response(read_log_text(os.path.join(logs, m["log"])))


def seed_from_rung(py, sdk, proj, xbe, logs, env, out, say):
    """Feed a spin rung's logs to tools.seed_from_log as first_boot does.
    Number of seeds it added."""
    sys.path.insert(0, sdk)
    try:
        from tools import first_boot
    finally:
        sys.path.pop(0)
    lines = first_boot.seed_input(logs)
    if not lines:
        return 0
    feed = os.path.join(os.path.dirname(logs), "seed_input.log")
    with open(feed, "w", encoding="utf-8") as fh:
        fh.write("\n".join(lines) + "\n")
    seeds = os.path.join(proj, "config", "seed_functions.json")
    analysis = os.path.join(proj, "first_boot", "default_analysis.json")
    funcs = os.path.join(sdk, "tools", "disasm", "output", "functions.json")
    before = len(read(out))
    run(py + ["tools.seed_from_log", feed, xbe, "--functions", funcs,
              "--seeds", seeds, "--analysis-json", analysis], sdk, env, out, say)
    return first_boot.new_seeds(read(out)[before:])


# ---------------------------------------------------------------- export

def input_note(resp):
    if not resp or not resp[0]:
        return ""
    return " (test pad: %d press(es), %d new file(s) after the first)" % resp


def report_text(info):
    m = info.get("metrics")
    lines = [
        "# auto_recomp report: %s" % info["name"],
        "",
        "Made by auto_recomp (test tool, no AI) on %s." % info["when"],
        "",
        "- **Verdict: %s**" % info["verdict"],
        "- Best rung: %s" % info["best_rung"],
        "- SDK: %s" % info["sdk_commit"],
        "- Test pad: %s" % info["pad"],
        "- Goal: %s" % info["goal"],
    ]
    if info.get("input") and info["input"][0]:
        lines.append("- Test pad in the best run: %d press(es) fired, %d file(s) first"
                     " opened after the first press" % tuple(info["input"]))
    if m:
        lines.append("- Best run: alive %d of %s s, files %d, lit %d%%, flips %d, threads %d%s%s%s%s"
                     % (m["alive"], "%g" % m["secs"] if m.get("secs") else "?", m["files"],
                        m["lit"], m["flips"], m["threads"],
                        ", %.1f fps" % m["fps"] if m.get("fps") else "",
                        " CRASH" if m["crashed"] else "", " FROZE" if m["froze"] else "",
                        " exit %s" % m["exit"] if m.get("exit") else ""))
    if info.get("run_env"):
        lines.append("- Passed to the game, not locked: %s" % ", ".join(info["run_env"]))
    lines += ["", "## Switches locked into recomp.env", ""]
    lines += ["- `%s=%s`" % kv for kv in sorted(info["switches"].items())] or ["- none"]
    lines += ["", "## Rungs", "", "| Rung | Verdict | Exit | Presses | New files after |",
              "|---|---|---|---|---|"]
    lines += ["| %s | %s | %s | %d | %d |" % ((r["rung"], r["verdict"], r["exit"])
                                             + tuple(r.get("input") or (0, 0)))
              for r in info["rungs"]]
    lines += ["", "## What it means", "",
              "- running: the best run kept drawing a lit screen to its end. Look at "
              "`best_frame.png`: title screen, attract loop or menu.",
              "- responds: as running, and the test pad's presses got the title to "
              "load new files (a menu, garage or level). The best hint of playable.",
              "- froze / black / exited / crash: the switches did not get there. "
              "Probe logs stay in the project folder (`first_boot/round*/`, "
              "`auto_recomp/spin_*/`).",
              "- Playable is only known by playing it.",
              "- Host-side switches (controller profile, audio buffers) are not "
              "found by the probe and are not in this recomp.env.", ""]
    return "\n".join(lines)


def write_results(info, proj, say):
    """The report, summary and best frame into <proj>/auto_recomp. The list
    of project-relative paths to export."""
    out = os.path.join(proj, EXPORT_DIR)
    files = []
    for rel in ("recomp.env", os.path.join("config", "seed_functions.json"), "slow_chunks.txt"):
        if os.path.isfile(os.path.join(proj, rel)):
            files.append(rel)
    if info.get("best_frame") and bmp_to_png(info["best_frame"], os.path.join(out, "best_frame.png")):
        files.append(os.path.join(EXPORT_DIR, "best_frame.png"))
    elif info.get("best_frame"):
        say("best frame %s is not a BMP this can read: not exported" % info["best_frame"])
    with open(os.path.join(out, "report.md"), "w", encoding="utf-8", newline="\n") as fh:
        fh.write(report_text(info))
    with open(os.path.join(out, "summary.json"), "w", encoding="utf-8", newline="\n") as fh:
        json.dump(info, fh, indent=2, default=str)
    files += [os.path.join(EXPORT_DIR, "report.md"), os.path.join(EXPORT_DIR, "summary.json")]
    return files


def free_branch(repo, name):
    branch, n = name, 1
    while git(repo, "rev-parse", "--verify", "--quiet", "refs/heads/" + branch).returncode == 0:
        n += 1
        branch = "%s-%d" % (name, n)
    return branch


def export(info, proj, files, repo, push, say):
    """Commit files (paths relative to proj) to a new auto-recomp/<stamp>
    branch of repo (the project when repo is None), from HEAD, in a git
    worktree: the repo's own checkout, and any work in it, is not touched.
    Returns the branch, or None. A repo with no commits, or no git, gets the
    files copied in (an existing file kept as <file>.bak-<stamp>) and no
    commit."""
    dest = os.path.abspath(repo or proj)
    if not os.path.isdir(dest):
        say("export: %s is not a folder" % dest)
        return None
    if not is_git_root(dest) or git(dest, "rev-parse", "--verify", "--quiet", "HEAD").returncode:
        if os.path.normcase(dest) != os.path.normcase(os.path.abspath(proj)):
            for rel in files:
                target = os.path.join(dest, rel)
                os.makedirs(os.path.dirname(target), exist_ok=True)
                if os.path.isfile(target):
                    shutil.copyfile(target, "%s.bak-%s" % (target, info["stamp"]))
                shutil.copyfile(os.path.join(proj, rel), target)
        say("export: %s is not a git repo with a commit: files %s, nothing committed"
            % (dest, "left in the project" if dest == os.path.abspath(proj) else "copied in"))
        return None

    branch = free_branch(dest, "auto-recomp/" + info["stamp"])
    wt = tempfile.mkdtemp(prefix="auto_recomp_wt_")
    os.rmdir(wt)
    r = git(dest, "worktree", "add", "-q", "-b", branch, wt, "HEAD")
    if r.returncode:
        say("export: git worktree failed: %s" % (r.stderr or r.stdout).strip())
        git(dest, "branch", "-D", branch)
        return None
    committed = False
    try:
        for rel in files:
            target = os.path.join(wt, rel)
            os.makedirs(os.path.dirname(target), exist_ok=True)
            shutil.copyfile(os.path.join(proj, rel), target)
        r = git(wt, "add", "-f", "--", *[f.replace("\\", "/") for f in files])
        if r.returncode:
            say("export: git add failed: %s" % (r.stderr or r.stdout).strip())
            return None
        ident = []
        if not git(wt, "config", "user.email").stdout.strip():
            ident = ["-c", "user.name=auto_recomp", "-c", "user.email=auto_recomp@localhost"]
        msg = ("auto_recomp: %s reaches '%s'\n\nSwitches locked: %s\nBest rung: %s\nSDK: %s\n"
               % (info["name"], info["verdict"],
                  ", ".join("%s=%s" % kv for kv in sorted(info["switches"].items())) or "none",
                  info["best_rung"], info["sdk_commit"]))
        r = git(wt, *ident, "commit", "-q", "-m", msg)
        if r.returncode:
            say("export: commit failed: %s" % (r.stderr or r.stdout).strip())
            return None
        committed = True
        say("export: committed %d file(s) on branch %s of %s" % (len(files), branch, dest))
        if push:
            r = git(wt, "push", "-u", "origin", branch)
            say("export: push %s" % ("done" if r.returncode == 0 else
                                     "failed: " + (r.stderr or r.stdout).strip()))
        return branch
    finally:
        git(dest, "worktree", "remove", "--force", wt)
        shutil.rmtree(wt, ignore_errors=True)
        git(dest, "worktree", "prune")
        if not committed:
            git(dest, "branch", "-D", branch)     # no empty branch left behind


# ---------------------------------------------------------------- main

def parse(argv, ask=input):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game-dir", help="the game's files (default.xbe and the rest), or a"
                    " folder of such folders to pick one from")
    ap.add_argument("--random", action="store_true",
                    help="with a folder of games: pick one at random instead of asking")
    ap.add_argument("--xbe", help="the XBE (default: <game-dir>/default.xbe)")
    ap.add_argument("--sdk", default=os.path.dirname(os.path.dirname(HERE)),
                    help="xboxrecomp checkout (default: the one holding this file)")
    ap.add_argument("--work", default=None,
                    help="where new projects go (default: <sdk>/../auto_recomp_work)")
    ap.add_argument("--project", help="project folder (default: <work>/<game folder name>)")
    ap.add_argument("--repo", help="game repo to commit the results to (default: the project)")
    ap.add_argument("--push", action="store_true", help="push the export branch to origin")
    ap.add_argument("--rounds", type=int, default=4, help="first_boot rounds (4)")
    ap.add_argument("--final-secs", type=float, default=150,
                    help="first_boot's final run (150); the ladder goes longer")
    ap.add_argument("--pad", choices=("seed", "none"), default="seed",
                    help="seed = generic Start/A test pad (default); none = no input")
    ap.add_argument("--run-env", action="append", default=[], metavar="KEY=VALUE",
                    help="pass this to every game run, never locked (repeatable)")
    ap.add_argument("--goal", choices=sorted(GOALS), default="title",
                    help="title: stop once a lit screen keeps drawing (default);"
                         " play: go on until the test pad's presses load something")
    ap.add_argument("--no-spin", action="store_true", help="first_boot only, no ladder")
    ap.add_argument("--max-hours", type=float, default=0,
                    help="start no ladder rung after this many hours (0 = no limit)")
    ap.add_argument("--fresh", action="store_true",
                    help="delete the project folder first (only one auto_recomp made)")
    ap.add_argument("--skip-check", action="store_true", help="skip tools.setup_check")
    a = ap.parse_args(argv)
    if a.goal == "play" and a.pad == "none":
        ap.error("--goal play needs the test pad (--pad seed)")
    for kv in a.run_env:
        if "=" not in kv:
            ap.error("--run-env wants KEY=VALUE, got %r" % kv)
    if not a.game_dir:
        a.game_dir = ask("Game folder (holds default.xbe) or a folder of games: ").strip().strip('"')
        if a.repo is None:
            r = ask("Game repo to commit the results to (Enter = the new project): ")
            a.repo = r.strip().strip('"') or None
    if a.game_dir and not a.xbe and not os.path.isfile(os.path.join(a.game_dir, "default.xbe")):
        games = games_in(a.game_dir)
        if games:
            if a.random:
                a.game_dir = random.choice(games)
            else:
                for i, g in enumerate(games, 1):
                    print("%3d  %s" % (i, os.path.basename(g)))
                pick = ask("Which game (number): ").strip()
                if not pick.isdigit() or not 1 <= int(pick) <= len(games):
                    ap.error("no game picked")
                a.game_dir = games[int(pick) - 1]
    return a


def main(argv=None, ask=input):
    try:
        sys.stdout.reconfigure(errors="replace", line_buffering=True)
    except (AttributeError, ValueError):
        pass
    a = parse(argv, ask)
    say = Log()
    sdk = os.path.abspath(a.sdk)
    game_dir = os.path.abspath(a.game_dir)
    xbe = os.path.abspath(a.xbe or os.path.join(game_dir, "default.xbe"))
    if not os.path.isfile(xbe):
        print("no XBE at %s" % xbe)
        return 2
    if not os.path.isfile(os.path.join(sdk, "tools", "first_boot.py")):
        print("%s is not an xboxrecomp checkout with tools/first_boot.py (use --sdk)" % sdk)
        return 2
    if a.repo and not os.path.isdir(a.repo):
        print("--repo %s is not a folder" % a.repo)
        return 2
    name = os.path.basename(game_dir.rstrip("\\/"))
    work = os.path.abspath(a.work or os.path.join(os.path.dirname(sdk), "auto_recomp_work"))
    proj = os.path.abspath(a.project or os.path.join(work, slug_of(name)))
    marker = os.path.join(proj, EXPORT_DIR, MARKER)
    if a.fresh and os.path.isdir(proj):
        if not os.path.isfile(marker):
            print("--fresh: %s was not made by auto_recomp; not deleting it" % proj)
            return 2
        shutil.rmtree(proj)

    lock = take_lock(sdk)
    if not lock:
        print("another auto_recomp is using %s (lock file %s). If none is running,"
              " delete that file." % (sdk, os.path.join(sdk, LOCK)))
        return 2
    try:
        return _main(a, say, sdk, game_dir, xbe, name, work, proj, marker)
    finally:
        os.remove(lock)


def _main(a, say, sdk, game_dir, xbe, name, work, proj, marker):
    t0 = time.time()
    py = [sys.executable, "-m"]
    env = run_env(os.environ, sdk, a.run_env)
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M")
    os.makedirs(work, exist_ok=True)
    pre = os.path.join(work, "%s.auto_recomp_start.log" % slug_of(name))
    say("auto_recomp %s: %s -> %s" % (stamp, xbe, proj))

    # 0. is this PC ready?
    if not a.skip_check:
        code = run(py + ["tools.setup_check", "--xbe", xbe, "--log", ""], sdk, env, pre, say)
        if code:
            say("setup_check found a FAIL (above, also in %s). Fix it, or --skip-check." % pre)
            return 2

    # 1. fresh project (an existing one is reused)
    made = not os.path.exists(proj)
    if made or not os.path.isfile(os.path.join(proj, "CMakeLists.txt")):
        code = run(py + ["tools.new_game", proj, "--xbe", xbe], sdk, env, pre, say)
        if code:
            say("new_game failed (exit %d): see %s" % (code, pre))
            return 1
    os.makedirs(os.path.join(proj, EXPORT_DIR), exist_ok=True)
    if made:
        open(marker, "a").close()
    say.to(os.path.join(proj, EXPORT_DIR, "auto_recomp.log"))
    if not made:
        say("reusing %s (its recomp.env and seeds carry on)" % proj)

    # 2. seed a test pad
    pad_note = "none"
    if a.pad == "seed":
        pad = os.path.join(proj, EXPORT_DIR, "pad_seed.txt")
        with open(pad, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(pad_seed(longest_run(a.final_secs)))
        env["RECOMP_PAD_SCRIPT"] = "@" + pad
        pad_note = "Start/A every 4 s from 45 s (%s)" % os.path.basename(pad)
        say("test pad: %s" % pad)
    env["RECOMP_GAME_DIR"] = game_dir

    rungs = []

    def keep_frame(src, label):
        """A rung's best frame, copied out of the logs a later rung may
        overwrite (a re-lift runs first_boot's round1 again)."""
        if not src or not os.path.isfile(src):
            return None
        dst = os.path.join(proj, EXPORT_DIR, "frames", label + ".bmp")
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(src, dst)
        return dst

    fb_out = os.path.join(proj, EXPORT_DIR, "first_boot.txt")
    lift_lock = guest_lock_on(env_switches(os.path.join(proj, "recomp.env")))

    def boot(label, final_secs, rounds):
        nonlocal lift_lock
        lift_lock = guest_lock_on(env_switches(os.path.join(proj, "recomp.env")))
        code, m, frame, resp = first_boot_rung(py, sdk, proj, game_dir, xbe, rounds,
                                               final_secs, env, fb_out, say)
        v = verdict(m, resp) if find_exe(proj) else "no-build"
        frame = keep_frame(frame, label)
        rungs.append({"rung": label, "verdict": v, "exit": code, "input": resp})
        say("%s: %s%s" % (label, v, input_note(resp)))
        return {"rung": label, "verdict": v, "metrics": m, "frame": frame, "input": resp}

    goal = GOALS[a.goal]

    def done():
        return RANK[best["verdict"]] >= RANK[goal]

    # 3. first_boot
    best = boot("first_boot", a.final_secs, a.rounds)

    # 4. spin the ladder
    relifts = 0
    if not done() and best["verdict"] != "no-build" and not a.no_spin:
        for label, extra in LADDER:
            if a.max_hours and time.time() - t0 > a.max_hours * 3600:
                say("--max-hours %g reached: no more rungs" % a.max_hours)
                break
            exe = find_exe(proj)
            if not exe:
                break
            out = os.path.join(proj, EXPORT_DIR, "spin_" + label)
            shutil.rmtree(out, ignore_errors=True)
            os.makedirs(out)
            txt = os.path.join(out, "probe.txt")
            code = run(py + ["tools.env_probe", exe, "--lock", "--env",
                             os.path.join(proj, "recomp.env"), "--logs",
                             os.path.join(out, "logs"), "--xbe", xbe] + extra,
                       proj, env, txt, say)
            m2 = last_metrics(read(txt))
            r2 = rung_response(m2, os.path.join(out, "logs"))
            v2 = verdict(m2, r2)
            rungs.append({"rung": label, "verdict": v2, "exit": code, "input": r2})
            say("spin %s: %s%s" % (label, v2, input_note(r2)))
            f2 = os.path.join(out, "logs", "best_frame.bmp")
            this = {"rung": label, "verdict": v2, "metrics": m2,
                    "frame": keep_frame(f2, label), "input": r2}
            if RANK[v2] >= RANK[best["verdict"]]:
                best = this
            # Re-lift when the lift must change: new functions found, or the
            # guest lock turned on (its loops need --back-edge-yield).
            seeds = seed_from_rung(py, sdk, proj, xbe, os.path.join(out, "logs"), env,
                                   os.path.join(out, "seed.txt"), say)
            now_lock = guest_lock_on(env_switches(os.path.join(proj, "recomp.env")))
            if (seeds or now_lock != lift_lock) and relifts < RELIFTS:
                relifts += 1
                why = ("%d new seed(s)" % seeds if seeds else
                       "RECOMP_GUEST_LOCK now %s" % ("on" if now_lock else "off"))
                say("re-lift after %s: %s" % (label, why))
                fs = float(extra[extra.index("--final-secs") + 1])
                again = boot("relift-" + label, fs, 2)
                if RANK[again["verdict"]] >= RANK[best["verdict"]]:
                    best = again
            if done():
                break

    # 5. export
    head = git(sdk, "rev-parse", "--short", "HEAD").stdout.strip() or "?"
    br = git(sdk, "rev-parse", "--abbrev-ref", "HEAD").stdout.strip() or "?"
    info = {
        "name": name, "when": datetime.datetime.now().isoformat(timespec="minutes"),
        "stamp": stamp, "verdict": best["verdict"], "best_rung": best["rung"],
        "metrics": best["metrics"], "rungs": rungs, "best_frame": best["frame"],
        "input": best.get("input"), "goal": a.goal,
        "switches": env_switches(os.path.join(proj, "recomp.env")),
        "sdk_commit": "%s (%s)" % (head, br), "pad": pad_note,
        "run_env": list(a.run_env), "project": proj, "xbe": os.path.basename(xbe),
    }
    files = write_results(info, proj, say)
    branch = export(info, proj, files, a.repo, a.push, say)
    say("")
    say("RESULT: %s (best rung: %s)%s" % (info["verdict"], info["best_rung"],
                                          "; branch " + branch if branch else ""))
    say("switches: %s" % (", ".join("%s=%s" % kv for kv in sorted(info["switches"].items()))
                          or "none"))
    say("report: %s" % os.path.join(proj, EXPORT_DIR, "report.md"))
    return 0 if RANK[info["verdict"]] >= RANK[GOALS[a.goal]] else 3


if __name__ == "__main__":
    sys.exit(main())
