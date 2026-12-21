"""auto_recomp: one game folder in, a playable build and a report out. No AI.

TEST TOOL. Not part of the SDK and not for upstream.

It only drives the SDK's own tools, in the order a person would:

  0. tools.setup_check  is this PC ready (cmake, compiler, Python modules,
                        the XBE readable)? Stops here if not.
  1. tools.new_game     fresh project from templates/new-game (every switch
                        off but the window). An existing project is reused.
  2. test pad           a generic pad script (Start, then A, every 4 s from
                        45 s on), so the probe's long runs can get past a
                        "press Start" screen and its late pass tries RECOMP_USB
  3. tools.first_boot   lift, build, tools.env_probe --lock, seed_from_log,
                        round after round
  4. spin               when the goal is not reached: tools.env_probe again on
                        the built exe, up a ladder of longer runs, more passes
                        and more branches. After a rung, functions its runs
                        found missing are seeded, and a seed or a newly locked
                        RECOMP_GUEST_LOCK (the lift changes with it) sends it
                        back to first_boot to re-lift before the next rung.
  5. package            dist/<game>/: the exe (and its .pdb and any .dll),
                        recomp.env, host.env (this PC's own settings: the
                        controller profile, audio buffers), play.bat and a
                        README, zipped. Never any of the game's own files:
                        play.bat asks the player for their own copy.
  6. look               the packaged exe runs once from dist/, as a player
                        would start it, with a frame saved at every [GPU]
                        report (10 s). The frames say black, still or moving,
                        and whether the picture changed after the first press
                        (a menu answering). It also proves the package starts
                        and reads its own recomp.env.
  7. pad ladder         --goal play only: when the presses got no response,
                        other generic pads (A alone, Start held, B then A,
                        down then A) get a look run each.
  8. export             recomp.env, config/seed_functions.json, slow_chunks.txt
                        (chunks build_watch builds at /Od), the pad that worked
                        (config/test_pad.txt), the best frame and a report,
                        committed on a new auto-recomp/<date> branch of the
                        game repo (never main; the repo's own checkout is not
                        touched: a git worktree does it). --push pushes it.

Verdicts, from the runs' numbers (best first):
  responds  running, and after the test pad's first press the title opened
            files it had not opened before (at least RESPONDS_FILES): the
            presses took it somewhere, a menu, a garage, a level
  running   the run lived to its end, did not crash or freeze, and its last
            frame is lit
  froze     it drew, then its frames stopped
  black     it lived, but its last frame is black or nothing was drawn
  exited    the title quit or rebooted early ([EXIT] line)
  crash     the run crashed
  no-run    the game never ran
  no-build  no exe came out of the build
"running" is a screen that keeps drawing: a title screen, an attract loop or a
menu. The look run's frames and best_frame.png say which; only playing says
"playable". --goal title (default) stops climbing at running; --goal play
climbs until the presses get a response.

A run that stops (Ctrl+C, a crash, a reboot) resumes at the next run from the
last finished rung (--restart starts the rungs over; a new SDK commit or XBE
starts over by itself). Before every step that builds or runs a game it waits
while another probe, build or game runs anywhere on the PC (--no-wait to skip):
two at once skew both sets of numbers.

Run it from anywhere (Windows: py -3, Linux: python3):

    py -3 auto_recomp.py --game-dir "D:/games/My Game"
    py -3 auto_recomp.py --game-dir "D:/games/My Game" --repo "D:/repos/my-game-recomp"
    py -3 auto_recomp.py --game-dir "D:/games"      (a folder of games: pick one)
    py -3 auto_recomp.py --game-dir "D:/games" --all   (test aid: each in turn)
    py -3 auto_recomp.py                            (asks)

RECOMP_* variables in the shell are not passed to the game (they would skew
every probe run without showing in recomp.env); --run-env KEY=VALUE passes one
on purpose (a host-side switch), never locked, and it goes into host.env.

Exit code: 0 goal reached (and the package checked out, when made), 3 not,
2 bad input or PC not ready, 130 stopped with Ctrl+C.
"""

from __future__ import annotations

import argparse
import datetime
import glob
import hashlib
import json
import os
import random
import re
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import threading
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

# Generic test pads: (name, what it does, [(button, hold ms)] pressed in turn).
# Times count from the title's first pad read; nothing here names a game.
PADS = [
    ("start-a", "Start, then A", [("start", 150), ("a", 150)]),
    ("a", "A alone", [("a", 150)]),
    ("start-hold", "Start held 1 s, then A", [("start", 1000), ("a", 150)]),
    ("b-a", "B, then A (backs out of a movie or a disclaimer)", [("b", 150), ("a", 150)]),
    ("down-a", "Down, then A (the next menu item)", [("down", 150), ("a", 150)]),
]
PAD_START, PAD_EVERY = 45, 4      # first press at 45 s, one every 4 s

EXPORT_DIR = "auto_recomp"
MARKER = ".made_by_auto_recomp"
LOCK = ".auto_recomp.lock"
TIMED_OUT = 124

_METRICS = re.compile(r"alive (\d+) files (\d+) lit (\d+) flips (\d+) threads (\d+)"
                      r"( CRASH)?( FROZE)?( \(exit: [^)]*\))?")
_ENV_LINE = re.compile(r"^\s*(RECOMP_[A-Za-z0-9_]+)\s*=\s*(\S.*?)\s*$")
_FINAL = re.compile(r"^final run, ([0-9.]+)s:")
_PAD_STEP = re.compile(r"PAD: t=\d+ ms step \d+")
_FILE_OK = re.compile(r"\[FILE\] (.+?) \(disp \d+ opts .*?-> 0x00000000\s*$", re.M)
_KEPT_LOG = re.compile(r"^The kept set's own run: ([^,]+),")
_FLIPS = re.compile(r"\[GPU\] [\d.]+ fps \((\d+) flips\)")
_FPS = re.compile(r"\[GPU\] ([\d.]+) fps \(\d+ flips\)")
_THREAD = re.compile(r"PsCreateSystemThreadEx #(\d+)")
_EXIT = re.compile(r"\[EXIT\] (.+?)\s*$|\*\*\* (KeBugCheck(?:Ex)?: code=0x[0-9A-Fa-f]+)", re.M)
_ENV_FROM = re.compile(r"\[ENV\] switches from (.+?)\s*$", re.M)
_STOP_HINT = re.compile(r"\[(WAIT|D3D|CRASH|EXIT|ICALL|UNIMPL|WATCHDOG)\]|KeBugCheck|"
                        r"FAILED|unimplemented", re.I)
_END = (b"[EXIT]", b"KeBugCheck")

VERDICTS = ("no-build", "no-run", "crash", "exited", "black", "froze", "running", "responds")
GOALS = {"title": "running", "play": "responds"}
RESPONDS_FILES = 3    # new files after the first press for "responds" (noise: 1-2)
RANK = {v: i for i, v in enumerate(VERDICTS)}

STILL = 3.0           # mean change of a 32x18 grey grid (0-255) under this: still
CHANGED = 12.0        # over this between the frames around a press: it changed

# Busy check: another first boot, probe, build or game on this PC.
_BUSY = re.compile(r"tools[.\\/]+(first_boot|env_probe|build_watch)\b|auto_recomp\.py|"
                   r"[\\/]cl\.exe\b|[\\/]build(?:_dev)?[\\/](?:Release[\\/])?[^\\/\"]+\.exe\b",
                   re.I)


# ---------------------------------------------------------------- reading

def slug_of(name):
    s = re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-")
    return s or "game"


def last_metrics(probe_text):
    """The numbers of the last run env_probe reported for a whole set of
    switches (the final run, or the kept set's own run after the late or the
    speed pass), with the run's length and log: a dict, or None."""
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


def measure_log(log_text, alive, secs, code, lit):
    """last_metrics()'s numbers for a run this tool ran itself (the look run),
    the way env_probe reads its own runs."""
    flips = [int(n) for n in _FLIPS.findall(log_text)]
    rates = [float(f) for f in _FPS.findall(log_text)]
    ex = (_EXIT.findall(log_text) or [("", "")])[-1]
    return {
        "alive": round(alive, 1), "secs": float(secs), "lit": int(lit),
        "files": len(set(_FILE_OK.findall(log_text))),
        "flips": max(flips, default=0),
        "threads": max((int(n) for n in _THREAD.findall(log_text)), default=0),
        "crashed": ((code not in (None, 0) and not ex[0]) or "[CRASH]" in log_text
                    or "KeBugCheck" in log_text),
        "froze": len(flips) >= 2 and flips[-1] == flips[-2] > 2,
        "exit": "".join(ex),
        "fps": rates[len(rates) * 3 // 4] if rates else None,
        "log": "look.log",
    }


def verdict(m, response=None):
    """One word for how far a run got (see the top); response is
    input_response() of its log."""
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


def stop_hints(log_text, n=20):
    """The last lines of a log that say where a title waits or fails."""
    lines = [ln.rstrip() for ln in log_text.splitlines() if _STOP_HINT.search(ln)]
    return lines[-n:]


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


def pad_script(name, until, start=PAD_START, every=PAD_EVERY):
    """A generic test pad (PADS) as RECOMP_PAD_SCRIPT lines: its presses in
    turn, every `every` s from `start` s after the title's first pad read,
    until `until` s. The runtime holds 256 entries."""
    steps = next(p[2] for p in PADS if p[0] == name)
    out, t, i = [], start, 0
    while t <= until and len(out) < 250:
        button, hold = steps[i % len(steps)]
        out.append("%d:%s" % (t * 1000, button) + (":%d" % hold if hold != 150 else ""))
        t += every
        i += 1
    return "\n".join(out) + "\n"


def pad_seed(final_secs, start=PAD_START, every=PAD_EVERY):
    """The default test pad: Start, then A (PADS[0])."""
    return pad_script("start-a", final_secs, start, every)


def longest_run(first_final, look_secs=0):
    return max([first_final, look_secs]
               + [float(r[1][r[1].index("--final-secs") + 1]) for r in LADDER])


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


def file_sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


# ---------------------------------------------------------------- pictures

def read_bmp(path):
    """(width, height, rows top first as bytes of B,G,R[,X], bytes a pixel)
    of an uncompressed 24/32-bit BMP, or None."""
    try:
        with open(path, "rb") as f:
            d = f.read()
        if d[:2] != b"BM":
            return None
        off = struct.unpack_from("<I", d, 10)[0]
        w = struct.unpack_from("<i", d, 18)[0]
        hh = struct.unpack_from("<i", d, 22)[0]
        bpp = struct.unpack_from("<H", d, 28)[0]
        comp = struct.unpack_from("<I", d, 30)[0]
    except (OSError, TypeError, struct.error):
        return None
    h = abs(hh)
    if bpp not in (24, 32) or comp not in (0, 3) or w <= 0 or h <= 0:
        return None
    bpx, row = bpp // 8, (w * (bpp // 8) + 3) & ~3
    if off + row * (h - 1) + w * bpx > len(d):
        return None
    rows = []
    for y in range(h):
        src = (h - 1 - y) if hh > 0 else y          # positive height: bottom-up
        rows.append(d[off + src * row: off + src * row + w * bpx])
    return w, h, rows, bpx


def bmp_to_png(bmp, png):
    """An uncompressed 24/32-bit BMP as a PNG, standard library only. False
    when it can't read it."""
    b = read_bmp(bmp)
    if not b:
        return False
    w, h, rows, bpx = b
    raw = bytearray()
    for line in rows:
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


def signature(path, gw=32, gh=18):
    """(percent lit, gw x gh grey grid) of a BMP, or None."""
    b = read_bmp(path)
    if not b:
        return None
    w, h, rows, bpx = b
    grid, lit, seen = [], 0, 0
    for gy in range(gh):
        line = rows[min(h - 1, (2 * gy + 1) * h // (2 * gh))]
        for gx in range(gw):
            i = min(w - 1, (2 * gx + 1) * w // (2 * gw)) * bpx
            bl, g, r = line[i], line[i + 1], line[i + 2]
            grid.append((r * 299 + g * 587 + bl * 114) // 1000)
            seen += 1
            lit += r > 16 or g > 16 or bl > 16
    return 100 * lit // seen, grid


def sig_diff(a, b):
    """Mean change between two signature() grids, 0-255."""
    if not a or not b or len(a[1]) != len(b[1]):
        return 255.0
    return sum(abs(x - y) for x, y in zip(a[1], b[1])) / len(a[1])


def picture(frames, log_text):
    """What a run's frames (one per [GPU] report, in order) show:
    {"frames", "kind": none/black/still/moving, "lit", "press_frame",
     "press_change": True/False/None}. press_change is True when the picture
    was still before the test pad's first press and changed after it (a
    menu answering), False when it did not change, None when there is no
    telling (no press, too few frames, or it was moving anyway)."""
    sigs = [s for s in (signature(f) for f in frames) if s]
    out = {"frames": len(sigs), "kind": "none", "lit": 0, "press_frame": None,
           "press_change": None}
    if not sigs:
        return out
    out["lit"] = sigs[-1][0]
    tail = [sig_diff(a, b) for a, b in zip(sigs[-4:], sigs[-3:])]
    if sigs[-1][0] <= 5:
        out["kind"] = "black"
    elif tail and max(tail) >= STILL:
        out["kind"] = "moving"
    else:
        out["kind"] = "still"
    first = _PAD_STEP.search(log_text)
    if first:
        k = len(_FLIPS.findall(log_text[:first.start()]))   # frames before it
        out["press_frame"] = k
        if 2 <= k and k + 1 < len(sigs):
            if sig_diff(sigs[k - 2], sigs[k - 1]) < STILL:
                out["press_change"] = sig_diff(sigs[k - 1], sigs[k + 1]) > CHANGED
    return out


# ---------------------------------------------------------------- processes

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


def _popen_group():
    """Popen arguments that put a child in its own group, so a time limit can
    end it with everything it started."""
    if os.name == "nt":
        return {"creationflags": subprocess.CREATE_NEW_PROCESS_GROUP}
    return {"start_new_session": True}


def kill_tree(p):
    if p.poll() is not None:
        return
    if os.name == "nt":
        subprocess.run(["taskkill", "/PID", str(p.pid), "/T", "/F"], capture_output=True)
    else:
        try:
            os.killpg(p.pid, signal.SIGKILL)
        except OSError:
            p.kill()
    try:
        p.wait(30)
    except subprocess.TimeoutExpired:
        pass


def run(cmd, cwd, env, out_path, say, timeout=None):
    """Run cmd, its output shown and appended to out_path. Exit code: 127
    when it could not start, TIMED_OUT when timeout (s) ran out first (it
    and everything it started are ended)."""
    say("$ " + " ".join('"%s"' % c if " " in c else c for c in cmd))
    with open(out_path, "a", encoding="utf-8") as fh:
        fh.write("\n$ %s\n" % " ".join(cmd))
        try:
            p = subprocess.Popen(cmd, cwd=cwd, env=env, stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT, text=True,
                                 encoding="utf-8", errors="replace", **_popen_group())
        except OSError as exc:
            say("could not start: %s" % exc)
            return 127

        def pump():
            for line in p.stdout:
                sys.stdout.write(line)
                sys.stdout.flush()
                fh.write(line)

        t = threading.Thread(target=pump, daemon=True)
        t.start()
        try:
            code = p.wait(timeout)
        except subprocess.TimeoutExpired:
            kill_tree(p)
            t.join(30)
            say("time limit reached after %d min: stopped" % (timeout // 60))
            return TIMED_OUT
        except BaseException:
            kill_tree(p)            # Ctrl+C: take the game and the tools down too
            raise
        t.join(30)
        return code


def run_game(cmd, cwd, env, secs, log_path):
    """Run a game exe up to secs, its output to log_path; stop at its first
    [EXIT] or bug check line, as env_probe does. (seconds alive, exit code or
    None when it was still running)."""
    start = time.monotonic()
    code = None
    with open(log_path, "wb") as log, open(log_path, "rb") as tail:
        try:
            p = subprocess.Popen(cmd, cwd=cwd, env=env, stdout=log,
                                 stderr=subprocess.STDOUT, **_popen_group())
        except OSError as exc:
            log.write(("could not start: %s\n" % exc).encode())
            return 0.0, 127
        seen = b""
        try:
            while time.monotonic() - start < secs:
                code = p.poll()
                seen = seen[-16:] + tail.read()
                if code is not None or any(m in seen for m in _END):
                    break
                time.sleep(0.1)
        finally:
            alive = time.monotonic() - start
            if code is None:
                kill_tree(p)
    return min(alive, secs), code


def pid_alive(pid):
    if pid <= 0:
        return False
    if os.name == "nt":
        import ctypes
        k = ctypes.windll.kernel32
        h = k.OpenProcess(0x1000, False, pid)     # PROCESS_QUERY_LIMITED_INFORMATION
        if not h:
            return ctypes.GetLastError() == 5     # access denied: it exists
        code = ctypes.c_ulong()
        k.GetExitCodeProcess(h, ctypes.byref(code))
        k.CloseHandle(h)
        return code.value == 259                  # STILL_ACTIVE
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


def take_lock(sdk, say=print):
    """The SDK checkout's lock (its tools write into their own output
    folders): the path, or None while a live run holds it. A lock whose run
    is gone (killed, crashed, rebooted) is taken over."""
    path = os.path.join(sdk, LOCK)
    for _ in range(2):
        try:
            fd = os.open(path, os.O_CREAT | os.O_EXCL | os.O_WRONLY)
        except FileExistsError:
            try:
                with open(path) as fh:
                    pid = int(fh.read().split()[0])
            except (OSError, ValueError, IndexError):
                pid = -1
            if pid != os.getpid() and pid_alive(pid):
                return None
            say("taking over a stale lock (its run, %d, is gone)" % pid)
            try:
                os.remove(path)
            except OSError:
                return None
            continue
        with os.fdopen(fd, "w") as fh:
            fh.write("%d %s\n" % (os.getpid(), datetime.datetime.now().isoformat()))
        return path
    return None


def processes():
    """[(pid, parent pid, command line)] of every process; [] when it can't
    tell."""
    try:
        if os.name == "nt":
            out = subprocess.run(
                ["powershell", "-NoProfile", "-NonInteractive", "-Command",
                 "Get-CimInstance Win32_Process | Select-Object ProcessId,ParentProcessId,"
                 "CommandLine | ConvertTo-Json -Compress"],
                capture_output=True, text=True, timeout=120).stdout
            data = json.loads(out) if out.strip() else []
            if isinstance(data, dict):
                data = [data]
            return [(int(d["ProcessId"]), int(d["ParentProcessId"] or 0),
                     d.get("CommandLine") or "") for d in data]
        out = subprocess.run(["ps", "-eo", "pid=,ppid=,args="], capture_output=True,
                             text=True, timeout=60).stdout
    except (OSError, ValueError, subprocess.SubprocessError):
        return []
    procs = []
    for line in out.splitlines():
        parts = line.split(None, 2)
        if len(parts) >= 2 and parts[0].isdigit() and parts[1].isdigit():
            procs.append((int(parts[0]), int(parts[1]), parts[2] if len(parts) > 2 else ""))
    return procs


PROCESS_LIST = processes      # tests replace these two
SLEEP = time.sleep


def busy_others(procs, me):
    """Command lines of processes building, probing or running a game that
    are not this run, its launchers above it or anything it started."""
    parent = {pid: ppid for pid, ppid, _ in procs}
    mine = {me}
    p = parent.get(me)
    while p and p not in mine:            # the launcher (py.exe, a .bat) above us
        mine.add(p)
        p = parent.get(p)

    def ours(pid):
        seen = set()
        while pid and pid not in seen:
            if pid == me:
                return True
            seen.add(pid)
            pid = parent.get(pid)
        return False

    return [cmd for pid, _, cmd in procs
            if pid not in mine and not ours(pid) and _BUSY.search(cmd)]


def wait_idle(say, what, poll=60, report_every=600):
    """Wait while another build, probe or game runs on this PC. Seconds waited."""
    waited, told = 0, -report_every
    while True:
        busy = busy_others(PROCESS_LIST(), os.getpid())
        if not busy:
            if waited:
                say("the PC is free after %d min: %s" % (waited // 60, what))
            return waited
        if waited - told >= report_every:
            told = waited
            say("waiting before %s: %d other build/probe/game process(es) running, e.g. %s"
                " (--no-wait to skip)" % (what, len(busy), busy[0][:160]))
        SLEEP(poll)
        waited += poll


def find_exe(proj):
    exe = (glob.glob(os.path.join(proj, "build", "Release", "*.exe"))
           or glob.glob(os.path.join(proj, "build", "*.exe")))
    return exe[0] if exe else None


def read(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as fh:
            return fh.read()
    except (OSError, TypeError):
        return ""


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


# ---------------------------------------------------------------- rungs

def first_boot_rung(py, sdk, proj, game_dir, xbe, rounds, final_secs, env, out, say,
                    timeout=None):
    """tools.first_boot; (exit code, metrics, frame, input response) of the
    last round it ran."""
    before = len(read(out))
    code = run(py + ["tools.first_boot", proj, "--game-dir", game_dir, "--xbe", xbe,
                     "--rounds", str(rounds), "--final-secs", "%g" % final_secs],
               sdk, env, out, say, timeout)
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


def lift_and_build(py, sdk, proj, xbe, env, out, say, deadline=None):
    """The lift and build steps of tools.first_boot, without its probe: for a
    rebuild with switches already locked. Exit code of the first step that
    failed, or 0."""
    sys.path.insert(0, sdk)
    try:
        from tools import first_boot
    finally:
        sys.path.pop(0)
    analysis = os.path.join(proj, "first_boot", "default_analysis.json")
    seeds = os.path.join(proj, "config", "seed_functions.json")
    gen = os.path.join(proj, "src", "recomp", "gen")
    os.makedirs(os.path.dirname(analysis), exist_ok=True)
    os.makedirs(gen, exist_ok=True)

    def step(cmd, cwd):
        left = None if deadline is None else max(0, int(deadline - time.time()))
        return run(cmd, cwd, env, out, say, left)

    seed_arg = ["--seed-functions", seeds] if os.path.isfile(seeds) else []
    for cmd in (py + ["tools.xbe_parser", xbe, "--json", analysis],
                py + ["tools.disasm", xbe, "--analysis-json", analysis] + seed_arg,
                py + ["tools.func_id", xbe], py + ["tools.abi_analysis", xbe]):
        code = step(cmd, sdk)
        if code:
            return code
    for c in glob.glob(os.path.join(gen, "*.c")):
        os.remove(c)          # a function that moved chunk must not stay in two
    extra = first_boot.lift_args(os.path.join(proj, "recomp.env"))
    code = step(py + ["tools.recomp", xbe, "--all", "--split", "250", "--split-functions", "1000",
                      "--gen-dir", gen] + extra, sdk)
    if code:
        return code
    code = step(["cmake", "-S", proj, "-B", os.path.join(proj, "build"),
                 "-DXBOXRECOMP_DIR=" + sdk.replace("\\", "/")], proj)
    if code:
        return code
    return step(py + ["tools.build_watch", proj, "--stall", "10"], sdk)


def ensure_sdk(sdk, url, ref, say=print):
    """An SDK checkout at sdk: cloned from url (and ref checked out) when it
    is not there. True when tools/first_boot.py is there after."""
    if os.path.isfile(os.path.join(sdk, "tools", "first_boot.py")):
        head = git(sdk, "rev-parse", "HEAD").stdout.strip()
        if ref and head and not head.startswith(ref) and not ref.startswith(head):
            say("note: the SDK at %s is at %s, the recipe was made with %s" % (sdk, head[:12], ref[:12]))
        return True
    if not url:
        return False
    if os.path.isdir(sdk) and os.listdir(sdk):
        say("%s is not empty and is not an SDK checkout: not cloning into it" % sdk)
        return False
    say("getting the SDK: git clone %s %s" % (url, sdk))
    os.makedirs(os.path.dirname(os.path.abspath(sdk)), exist_ok=True)
    r = subprocess.run(["git", "clone", "-q", url, sdk], capture_output=True, text=True)
    if r.returncode:
        say("git clone failed: %s" % (r.stderr or r.stdout).strip())
        return False
    if ref:
        r = git(sdk, "checkout", "-q", ref)
        if r.returncode:
            say("git checkout %s failed: %s" % (ref, (r.stderr or r.stdout).strip()))
            return False
    return os.path.isfile(os.path.join(sdk, "tools", "first_boot.py"))


# ---------------------------------------------------------------- package

PLAY_BAT = r"""@echo off
rem Starts {exe} with your own copy of the game. Made by auto_recomp.
setlocal EnableDelayedExpansion
cd /d "%~dp0"
if exist "game\default.xbe" goto run
if exist "play.cfg" set /p RECOMP_GAME_DIR=<play.cfg
if defined RECOMP_GAME_DIR if exist "!RECOMP_GAME_DIR!\default.xbe" goto run
set "RECOMP_GAME_DIR="
:ask
set /p "RECOMP_GAME_DIR=Folder with your own copy of the game (holds default.xbe): "
if not defined RECOMP_GAME_DIR goto ask
set "RECOMP_GAME_DIR=!RECOMP_GAME_DIR:"=!"
if not exist "!RECOMP_GAME_DIR!\default.xbe" (
    echo No default.xbe in "!RECOMP_GAME_DIR!".
    set "RECOMP_GAME_DIR="
    goto ask
)
>play.cfg echo !RECOMP_GAME_DIR!
:run
rem This PC's own settings: host.env lines win over recomp.env.
if exist "host.env" for /f "usebackq eol=# tokens=1,* delims==" %%A in ("host.env") do (
    if not "%%B"=="" set "%%A=%%B"
)
"%~dp0{exe}" > play.log 2>&1
if errorlevel 1 (
    echo {exe} stopped with an error. play.log has what it printed.
    pause
)
"""

HOST_ENV = """# host.env: this PC's own settings, not the game's. play.bat sets them before
# the game starts, and a line here wins over the same switch in recomp.env.
# Full list: xboxrecomp docs/runtime/environment-variables.md

# Controller: XInput pads work as they are. auto also finds other pads (the
# Steam Controller 2026, ...) when XInput has none. Add generic for any USB
# gamepad: RECOMP_HID=auto,generic. Empty = off.
RECOMP_HID=auto

# Audio crackles or drops out: more or larger device buffers (2-8, 128-4096).
# RECOMP_AUDIO_BUF_COUNT=8
# RECOMP_AUDIO_BUF_SAMPLES=1024
"""

README_TXT = r"""{name}: a static recompilation, made by auto_recomp on {when}.

This folder has no game files. You need your own copy of the original game.

Play
  {launcher_line}
  play.bat works without it: the first time it asks for the folder that
  holds your game's default.xbe (your own extracted copy) and remembers it
  in play.cfg. Or put the game's files in a folder named "game" here.

Files
  {exe}   the game, recompiled
  recomp.env  the switches this game needs (found by the probe; leave as is)
  host.env    this PC's own settings (controller, screen, audio)
  play.bat    starts the game with your copy and host.env
  rebuild\    the recomp files: the project recipe (no game code) and the
              tool that rebuilds the exe from your own default.xbe. Needs
              Python 3, Git, CMake and Visual Studio 2022.

Probe result: {verdict}. SDK {sdk}.
Never share the game's own files. Share this folder only without them.
"""

_GAME_FILES = re.compile(r"\.(xbe|iso|xiso|xmv|bik|sfd|wmv|xwb|xsb|xpr)$", re.I)


RECIPE_SKIP = {"build", "dist", "first_boot", "game", ".git", "auto_recomp", "xboxrecomp",
               ".launcher-target", "out", ".vs", "x64", "Release", "Debug"}
RECIPE_EXT = {".c", ".h", ".txt", ".json", ".env", ".toml", ".md", ".cmake", ".in", ".rc"}


def copy_recipe(proj, dest):
    """The project as a recipe: its CMake project, hand-written sources,
    recomp.env, seeds, slow_chunks.txt and test pad. Not src/recomp (the
    lifted code, made again from the player's own XBE), not builds, logs or
    any game file. The relative paths copied."""
    out = []
    for root, dirs, files in os.walk(proj):
        rel = os.path.relpath(root, proj)
        parts = [] if rel == "." else rel.replace("\\", "/").split("/")
        dirs[:] = sorted(d for d in dirs if d not in RECIPE_SKIP
                         and not (parts == ["src"] and d == "recomp"))
        for f in sorted(files):
            if _GAME_FILES.search(f) or os.path.splitext(f)[1].lower() not in RECIPE_EXT \
                    and f != "CMakeLists.txt" and f != ".gitignore":
                continue
            r = os.path.normpath(os.path.join(rel, f))
            os.makedirs(os.path.dirname(os.path.join(dest, r)) or dest, exist_ok=True)
            shutil.copyfile(os.path.join(root, f), os.path.join(dest, r))
            out.append(r.replace("\\", "/"))
    return out


def make_package(proj, exe, name, info, run_env_pairs, say):
    """dist/<slug>/: the exe with its .pdb and .dll files, recomp.env,
    host.env, play.bat, README.txt and rebuild/ (this tool and the project's
    recipe). Never a game file. finish_package() adds the launcher and zip.
    {"dir", "files", "bytes", "recipe"}."""
    slug = slug_of(name)
    root = os.path.join(proj, "dist", slug)
    shutil.rmtree(root, ignore_errors=True)
    os.makedirs(root)
    exe_name = os.path.basename(exe)
    picks = [exe] + sorted(glob.glob(os.path.join(os.path.dirname(exe), "*.dll")))
    pdb = os.path.splitext(exe)[0] + ".pdb"
    if os.path.isfile(pdb):
        picks.append(pdb)            # the fault handler names the function that crashed
    for f in picks:
        shutil.copy2(f, os.path.join(root, os.path.basename(f)))
    shutil.copyfile(os.path.join(proj, "recomp.env"), os.path.join(root, "recomp.env"))
    host = HOST_ENV
    if run_env_pairs:
        host += "\n# Passed to every probe run (--run-env):\n" + "\n".join(run_env_pairs) + "\n"
    for fname, text in (("host.env", host), ("play.bat", PLAY_BAT.format(exe=exe_name))):
        with open(os.path.join(root, fname), "w", encoding="utf-8", newline="\r\n") as fh:
            fh.write(text)
    rb = os.path.join(root, "rebuild")
    os.makedirs(rb)
    shutil.copyfile(os.path.abspath(__file__), os.path.join(rb, "auto_recomp.py"))
    recipe = copy_recipe(proj, os.path.join(rb, "recipe"))
    pk = {"dir": root, "recipe": recipe, "exe": exe_name, "launcher": None, "zip": None}
    check_package(pk)
    say("package: %s (exe, recomp.env, host.env, play.bat, rebuild\\ with %d recipe files)"
        % (root, len(recipe)))
    return pk


def check_package(pk):
    """Every file in the package, its size; RuntimeError (and no package)
    when one looks like a game file."""
    files, size = [], 0
    for r, _, fs in os.walk(pk["dir"]):
        for f in fs:
            files.append(os.path.relpath(os.path.join(r, f), pk["dir"]).replace("\\", "/"))
            size += os.path.getsize(os.path.join(r, f))
    bad = [f for f in files if _GAME_FILES.search(f) or f.lower().split("/")[0] == "game"]
    if bad:
        shutil.rmtree(pk["dir"])
        raise RuntimeError("package would hold game files: %s" % ", ".join(bad))
    pk["files"], pk["bytes"] = sorted(files), size
    return pk


def game_json(info, sdk, proj, exe_name):
    """What the launcher is compiled with for this game."""
    url = git(sdk, "remote", "get-url", "origin").stdout.strip()
    return {
        "name": info["name"], "slug": slug_of(info["name"]), "exe": exe_name,
        "xbe_sha256": info.get("xbe_sha256", ""), "sdk_url": url,
        "sdk_commit": git(sdk, "rev-parse", "HEAD").stdout.strip(),
        "verdict": info["verdict"], "goal": info["goal"], "made": info["when"],
        "recomp_env": read(os.path.join(proj, "recomp.env")),
        "switches": info["switches"],
    }


def launcher_name(name):
    clean = re.sub(r'[<>:"/\\|?*\x00-\x1f]+', "", name).strip(" .") or "Game"
    return clean + " Launcher" + (".exe" if os.name == "nt" else "")


def build_launcher(pk, gj, cache, env, say):
    """Compile the Rust launcher with this game baked in (build.rs reads
    AR_GAME_JSON) into the package. The exe's name, or None (no cargo, no
    launcher source beside this tool, or the build failed: play.bat still
    works)."""
    src = os.path.join(HERE, "launcher", "Cargo.toml")
    if not os.path.isfile(src):
        say("launcher: no launcher source beside this tool: skipped")
        return None
    if not shutil.which("cargo"):
        say("launcher: cargo (Rust) not found: skipped. play.bat still starts the game.")
        return None
    os.makedirs(cache, exist_ok=True)
    gpath = os.path.join(cache, "game-%s.json" % gj["slug"])
    with open(gpath, "w", encoding="utf-8") as fh:
        json.dump(gj, fh, indent=1)
    e = dict(env, AR_GAME_JSON=gpath, CARGO_TARGET_DIR=os.path.join(cache, "target"))
    code = run(["cargo", "build", "--release", "--manifest-path", src], HERE, e,
               os.path.join(cache, "cargo.log"), say)
    built = os.path.join(cache, "target", "release",
                         "recomp-launcher" + (".exe" if os.name == "nt" else ""))
    if code or not os.path.isfile(built):
        say("launcher: cargo build failed (exit %d, %s): skipped"
            % (code, os.path.join(cache, "cargo.log")))
        return None
    name = launcher_name(gj["name"])
    shutil.copy2(built, os.path.join(pk["dir"], name))
    with open(os.path.join(pk["dir"], "rebuild", "game.json"), "w", encoding="utf-8") as fh:
        json.dump(gj, fh, indent=1)
    say("launcher: %s" % name)
    return name


def finish_package(pk, proj, info, sdk, env, launcher, say):
    """After the look run, with the verdict known: the launcher (compiled for
    this game) and README.txt. seal_package() comes after the report."""
    exe_name = pk["exe"]
    if launcher:
        gj = game_json(info, sdk, proj, exe_name)
        pk["launcher"] = build_launcher(pk, gj, os.path.join(os.path.dirname(proj),
                                                             ".launcher-target"), env, say)
    line = ("Start \"%s\": play, settings, and a rebuild from your own XBE." % pk["launcher"]
            if pk["launcher"] else "Start play.bat.")
    with open(os.path.join(pk["dir"], "README.txt"), "w", encoding="utf-8", newline="\r\n") as fh:
        fh.write(README_TXT.format(name=info["name"], when=info["when"], exe=exe_name,
                                   verdict=info["verdict"], sdk=info["sdk_commit"],
                                   launcher_line=line))
    check_package(pk)
    return pk


def seal_package(pk, proj, info, zip_it, say):
    """Last: the report and summary into rebuild/recipe (a rebuild reads the
    name and verdict there), the game-file check again, the zip."""
    rdir = os.path.join(pk["dir"], "rebuild", "recipe", EXPORT_DIR)
    os.makedirs(rdir, exist_ok=True)
    for f in ("report.md", "summary.json"):
        src = os.path.join(proj, EXPORT_DIR, f)
        if os.path.isfile(src):
            shutil.copyfile(src, os.path.join(rdir, f))
    check_package(pk)
    if zip_it:
        dist = os.path.dirname(pk["dir"])
        base = os.path.join(dist, "%s-recomp-%s" % (os.path.basename(pk["dir"]), info["stamp"]))
        pk["zip"] = shutil.make_archive(base, "zip", root_dir=dist,
                                        base_dir=os.path.basename(pk["dir"]))
    say("package: %s (%d files, %.1f MB)%s" % (pk["dir"], len(pk["files"]), pk["bytes"] / 1e6,
                                               "; zip " + pk["zip"] if pk.get("zip") else ""))
    return pk


def look(exe, game_dir, env, secs, out_dir, pad_file=None):
    """Run exe (the packaged one) as a player would, for secs, with a frame
    at every [GPU] report. {"verdict", "metrics", "input", "picture",
    "env_file", "frames", "log", "hints"}."""
    shutil.rmtree(out_dir, ignore_errors=True)
    os.makedirs(out_dir)
    e = dict(env)
    e["RECOMP_GAME_DIR"] = game_dir
    e["RECOMP_FB_DUMP"] = os.path.join(out_dir, "frame")
    e.pop("RECOMP_PAD_SCRIPT", None)
    if pad_file:
        e["RECOMP_PAD_SCRIPT"] = "@" + pad_file
    log = os.path.join(out_dir, "look.log")
    alive, code = run_game([exe], os.path.dirname(exe), e, secs, log)
    text = read_log_text(log)
    frames = sorted(glob.glob(os.path.join(out_dir, "frame*.bmp")))
    pic = picture(frames, text)
    m = measure_log(text, alive, secs, code, pic["lit"])
    resp = input_response(text)
    used = _ENV_FROM.findall(text)
    return {"verdict": verdict(m, resp), "metrics": m, "input": resp, "picture": pic,
            "env_file": used[0] if used else None, "frames": frames, "log": log,
            "hints": stop_hints(text)}


# ---------------------------------------------------------------- report and export

def input_note(resp):
    if not resp or not resp[0]:
        return ""
    return " (test pad: %d press(es), %d new file(s) after the first)" % tuple(resp)


def _metrics_line(m):
    return ("alive %d of %s s, files %d, lit %d%%, flips %d, threads %d%s%s%s%s"
            % (m["alive"], "%g" % m["secs"] if m.get("secs") else "?", m["files"],
               m["lit"], m["flips"], m["threads"],
               ", %.1f fps" % m["fps"] if m.get("fps") else "",
               " CRASH" if m["crashed"] else "", " FROZE" if m["froze"] else "",
               " exit %s" % m["exit"] if m.get("exit") else ""))


def report_text(info):
    m = info.get("metrics")
    lines = [
        "# auto_recomp report: %s" % info["name"],
        "",
        "Made by auto_recomp (test tool, no AI) on %s." % info["when"],
        "",
        "- **Verdict: %s** (goal %s: %s)" % (info["verdict"], info["goal"],
                                           "reached" if info.get("reached") else "not reached"),
        "- Best: %s" % info["best_rung"],
        "- SDK: %s" % info["sdk_commit"],
        "- Test pad: %s" % info["pad"],
    ]
    if m:
        lines.append("- Best probe run: " + _metrics_line(m))
    if info.get("input") and info["input"][0]:
        lines.append("- Test pad in that run: %d press(es) fired, %d file(s) first"
                     " opened after the first press" % tuple(info["input"]))
    if info.get("run_env"):
        lines.append("- Passed to the game, not locked: %s" % ", ".join(info["run_env"]))
    lines += ["", "## Switches locked into recomp.env", ""]
    lines += ["- `%s=%s`" % kv for kv in sorted(info["switches"].items())] or ["- none"]
    lines += ["", "## Rungs", "", "| Rung | Verdict | Exit | Presses | New files after |",
              "|---|---|---|---|---|"]
    lines += ["| %s | %s | %s | %d | %d |" % ((r["rung"], r["verdict"], r["exit"])
                                             + tuple(r.get("input") or (0, 0)))
              for r in info["rungs"]]
    pk = info.get("package")
    if pk:
        lines += ["", "## Playable build", "",
                  "- Folder: `%s` (%d files, %.1f MB)" % (pk["dir"], len(pk["files"]),
                                                          pk["bytes"] / 1e6),
                  ("- Zip: `%s`" % pk["zip"]) if pk.get("zip") else "- Zip: not made",
                  "- Files: %s" % ", ".join(pk["files"]),
                  "- No game files. `play.bat` asks the player for their own copy."]
    lk = info.get("look")
    if lk:
        p = lk["picture"]
        lines += ["", "## Look run (the packaged exe, started as a player would)", "",
                  "- Verdict: %s%s" % (lk["verdict"], input_note(lk["input"])),
                  "- Run: " + _metrics_line(lk["metrics"]),
                  "- recomp.env read: %s" % (lk["env_file"] or "none (the package's was not read)"),
                  "- Picture: %s over %d frame(s), last %d%% lit" % (p["kind"], p["frames"],
                                                                     p["lit"]),
                  "- After the first press: %s" % {
                      True: "the picture changed (a menu answered)",
                      False: "the picture did not change",
                      None: "no telling"}[p["press_change"]]]
    pads = info.get("pads")
    if pads:
        lines += ["", "## Pad ladder", "",
                  "| Pad | Verdict | Presses | New files after | Picture changed |",
                  "|---|---|---|---|---|"]
        lines += ["| %s | %s | %d | %d | %s |" % (r["pad"], r["verdict"], r["input"][0],
                                                  r["input"][1], r["press_change"])
                  for r in pads]
    if info.get("hints") and not info.get("reached"):
        lines += ["", "## Where it stopped (last log lines about waits and failures)", "",
                  "```"] + info["hints"] + ["```"]
    lines += ["", "## What it means", "",
              "- responds: the test pad's presses got the title to load new files "
              "(a menu, garage or level). The best hint of playable.",
              "- running: a lit screen kept drawing to the end. Look at "
              "`best_frame.png`: title screen, attract loop or menu.",
              "- froze / black / exited / crash: the switches did not get there. "
              "Probe logs stay in the project (`first_boot/round*/`, `auto_recomp/spin_*/`).",
              "- Playable is only known by playing it.",
              "- Host-side settings (controller, audio buffers) are not in recomp.env: "
              "they are in the package's host.env.", ""]
    return "\n".join(lines)


def write_results(info, proj, say):
    """The report, summary and best frame into <proj>/auto_recomp. The list
    of project-relative paths to export."""
    out = os.path.join(proj, EXPORT_DIR)
    files = []
    for rel in ("recomp.env", os.path.join("config", "seed_functions.json"),
                "slow_chunks.txt", os.path.join("config", "test_pad.txt")):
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
        msg = ("auto_recomp: %s reaches '%s'\n\nSwitches locked: %s\nBest: %s\nSDK: %s\n"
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


# ---------------------------------------------------------------- state

def new_state(key):
    return {"key": key, "rungs": [], "best": None, "relifts": 0, "done": []}


def load_state(path, key, say):
    """The finished rungs of an earlier run of the same XBE on the same SDK
    commit and goal, or a fresh state."""
    try:
        with open(path, encoding="utf-8") as fh:
            st = json.load(fh)
    except (OSError, ValueError):
        return new_state(key)
    if st.get("key") != key:
        say("the earlier run was of another XBE, SDK commit or goal: the rungs start over")
        return new_state(key)
    if st.get("done"):
        say("resuming: done already: %s (--restart runs them again)" % ", ".join(st["done"]))
    return st


def save_state(path, st):
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as fh:
        json.dump(st, fh, indent=1, default=str)
    os.replace(tmp, path)


# ---------------------------------------------------------------- main

def parse(argv, ask=input):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game-dir", help="the game's files (default.xbe and the rest), or a"
                    " folder of such folders to pick one from")
    ap.add_argument("--random", action="store_true",
                    help="with a folder of games: pick one at random instead of asking")
    ap.add_argument("--all", action="store_true",
                    help="test aid: with a folder of games, run each in turn and write a"
                         " table (never the default)")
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
                    help="pass this to every game run, never locked (repeatable);"
                         " it goes into the package's host.env too")
    ap.add_argument("--goal", choices=sorted(GOALS), default="title",
                    help="title: stop once a lit screen keeps drawing (default);"
                         " play: go on until the test pad's presses load something")
    ap.add_argument("--no-spin", action="store_true", help="first_boot only, no ladder")
    ap.add_argument("--no-package", action="store_true", help="no dist folder, no look run")
    ap.add_argument("--no-zip", action="store_true", help="dist folder without the zip")
    ap.add_argument("--look-secs", type=float, default=150,
                    help="length of the look run and each pad ladder run (150)")
    ap.add_argument("--max-hours", type=float, default=0,
                    help="time limit per game: a rung still running then is stopped (0 = none)")
    ap.add_argument("--restart", action="store_true",
                    help="run every rung again (default: resume after the last finished one)")
    ap.add_argument("--fresh", action="store_true",
                    help="delete the project folder first (only one auto_recomp made)")
    ap.add_argument("--no-wait", action="store_true",
                    help="don't wait for other builds, probes or games on this PC")
    ap.add_argument("--skip-check", action="store_true", help="skip tools.setup_check")
    ap.add_argument("--no-launcher", action="store_true",
                    help="no launcher exe in the package (it needs Rust's cargo; play.bat"
                         " is always there)")
    ap.add_argument("--rebuild", action="store_true",
                    help="lift and build an existing project (a package's rebuild\\recipe)"
                         " from this XBE with its recomp.env as it is: no probe, then the"
                         " package and a look run")
    ap.add_argument("--sdk-url", help="git URL to clone the SDK from when --sdk has none")
    ap.add_argument("--sdk-ref", help="commit to check out after that clone")
    a = ap.parse_args(argv)
    if a.rebuild and (a.all or a.no_package):
        ap.error("--rebuild is for one project and makes its package: no --all or --no-package")
    if a.goal == "play" and a.pad == "none":
        ap.error("--goal play needs the test pad (--pad seed)")
    if a.all and (a.repo or a.project or a.xbe):
        ap.error("--all makes one project per game: no --repo, --project or --xbe")
    for kv in a.run_env:
        if "=" not in kv:
            ap.error("--run-env wants KEY=VALUE, got %r" % kv)
    if not a.game_dir:
        a.game_dir = ask("Game folder (holds default.xbe) or a folder of games: ").strip().strip('"')
        if a.repo is None and not a.all:
            r = ask("Game repo to commit the results to (Enter = the new project): ")
            a.repo = r.strip().strip('"') or None
    a.games = None
    if a.game_dir and not a.xbe and not os.path.isfile(os.path.join(a.game_dir, "default.xbe")):
        games = games_in(a.game_dir)
        if games and a.all:
            a.games = games
        elif games:
            if a.random:
                a.game_dir = random.choice(games)
            else:
                for i, g in enumerate(games, 1):
                    print("%3d  %s" % (i, os.path.basename(g)))
                pick = ask("Which game (number): ").strip()
                if not pick.isdigit() or not 1 <= int(pick) <= len(games):
                    ap.error("no game picked")
                a.game_dir = games[int(pick) - 1]
    if a.all and not a.games:
        ap.error("--all wants a folder of game folders (each holding default.xbe)")
    return a


def main(argv=None, ask=input):
    try:
        sys.stdout.reconfigure(errors="replace", line_buffering=True)
    except (AttributeError, ValueError):
        pass
    a = parse(argv, ask)
    sdk = os.path.abspath(a.sdk)
    if not ensure_sdk(sdk, a.sdk_url, a.sdk_ref):
        print("%s is not an xboxrecomp checkout with tools/first_boot.py (use --sdk, or"
              " --sdk-url to clone one there)" % sdk)
        return 2
    if a.repo and not os.path.isdir(a.repo):
        print("--repo %s is not a folder" % a.repo)
        return 2
    work = os.path.abspath(a.work or os.path.join(os.path.dirname(sdk), "auto_recomp_work"))
    lock = take_lock(sdk)
    if not lock:
        print("another auto_recomp is running on %s (lock file %s)." % (sdk, os.path.join(sdk, LOCK)))
        return 2
    try:
        if a.games:
            return run_all(a, sdk, work)
        return one_game(a, sdk, work, a.game_dir)[0]
    except KeyboardInterrupt:
        print("\nstopped. Run the same command again to resume after the last finished rung.")
        return 130
    finally:
        try:
            os.remove(lock)
        except OSError:
            pass


def run_all(a, sdk, work):
    """--all: every game in the folder in turn, one project each, and a table."""
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M")
    os.makedirs(work, exist_ok=True)
    table = os.path.join(work, "all-%s.md" % stamp)
    rows = []
    for g in a.games:
        print("\n=== %s ===" % os.path.basename(g))
        try:
            code, info = one_game(a, sdk, work, g)
        except KeyboardInterrupt:
            raise
        except Exception as exc:          # one game's failure must not end the rest
            code, info = 1, {"verdict": "error: %s" % exc}
        rows.append((os.path.basename(g), info or {}, code))
        with open(table, "w", encoding="utf-8", newline="\n") as fh:
            fh.write("# auto_recomp --all, %s\n\n| Game | Verdict | Goal | Look | Picture |"
                     " Switches |\n|---|---|---|---|---|---|\n" % stamp)
            for name, inf, c in rows:
                lk = inf.get("look") or {}
                fh.write("| %s | %s | %s | %s | %s | %s |\n" % (
                    name, inf.get("verdict", "?"), "reached" if inf.get("reached") else "no",
                    lk.get("verdict", "-"), (lk.get("picture") or {}).get("kind", "-"),
                    ", ".join("%s=%s" % kv for kv in sorted((inf.get("switches") or {}).items()))
                    or "-"))
    print("\ntable: %s" % table)
    return 0 if rows and all(c == 0 for _, _, c in rows) else 3


def recorded(proj):
    """The summary.json an earlier auto_recomp left in the project (a
    package's recipe carries it): {} when there is none."""
    try:
        with open(os.path.join(proj, EXPORT_DIR, "summary.json"), encoding="utf-8") as fh:
            got = json.load(fh)
        return got if isinstance(got, dict) else {}
    except (OSError, ValueError):
        return {}


def one_game(a, sdk, work, game_dir):
    """The whole flow for one game: (exit code, info or None)."""
    say = Log()
    game_dir = os.path.abspath(game_dir)
    xbe = os.path.abspath(a.xbe or os.path.join(game_dir, "default.xbe"))
    if not os.path.isfile(xbe):
        print("no XBE at %s" % xbe)
        return 2, None
    name = os.path.basename(game_dir.rstrip("\\/"))
    proj = os.path.abspath(a.project or os.path.join(work, slug_of(name)))
    marker = os.path.join(proj, EXPORT_DIR, MARKER)
    rec = {}
    if a.rebuild:
        if not os.path.isfile(os.path.join(proj, "CMakeLists.txt")):
            print("--rebuild: %s is not a project (copy a package's rebuild\\recipe there,"
                  " or give --project)" % proj)
            return 2, None
        rec = recorded(proj)
        name = rec.get("name") or name     # the player's folder may be named otherwise
    elif a.fresh and os.path.isdir(proj):
        if not os.path.isfile(marker):
            print("--fresh: %s was not made by auto_recomp; not deleting it" % proj)
            return 2, None
        shutil.rmtree(proj)

    t0 = time.time()
    py = [sys.executable, "-m"]
    env = run_env(os.environ, sdk, a.run_env)
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M")
    os.makedirs(work, exist_ok=True)
    pre = os.path.join(work, "%s.auto_recomp_start.log" % slug_of(name))
    say("auto_recomp %s%s: %s -> %s" % (stamp, " --rebuild" if a.rebuild else "", xbe, proj))
    xbe_sha = file_sha256(xbe)

    def left():
        """Seconds left of --max-hours (None: no limit)."""
        if not a.max_hours:
            return None
        return max(0, int(a.max_hours * 3600 - (time.time() - t0)))

    def idle(what):
        if not a.no_wait:
            wait_idle(say, what)

    # 0. is this PC ready?
    if not a.skip_check:
        code = run(py + ["tools.setup_check", "--xbe", xbe, "--log", ""], sdk, env, pre, say)
        if code:
            say("setup_check found a FAIL (above, also in %s). Fix it, or --skip-check." % pre)
            return 2, None

    # 1. fresh project (an existing one is reused)
    made = not os.path.exists(proj)
    if not a.rebuild and (made or not os.path.isfile(os.path.join(proj, "CMakeLists.txt"))):
        code = run(py + ["tools.new_game", proj, "--xbe", xbe], sdk, env, pre, say)
        if code:
            say("new_game failed (exit %d): see %s" % (code, pre))
            return 1, None
    os.makedirs(os.path.join(proj, EXPORT_DIR), exist_ok=True)
    if made:
        open(marker, "a").close()
    say.to(os.path.join(proj, EXPORT_DIR, "auto_recomp.log"))
    if a.rebuild:
        if rec.get("xbe_sha256") and rec["xbe_sha256"] != xbe_sha:
            say("note: this XBE is not the one the recipe was made from (another region or"
                " version?): its seeds and switches may not fit")
    elif not made:
        say("reusing %s (its recomp.env and seeds carry on)" % proj)

    # resume
    head = git(sdk, "rev-parse", "--short", "HEAD").stdout.strip() or "?"
    br = git(sdk, "rev-parse", "--abbrev-ref", "HEAD").stdout.strip() or "?"
    state_path = os.path.join(proj, EXPORT_DIR, "state.json")
    key = "%s %s %s" % (xbe_sha, head, a.goal)
    st = new_state(key) if a.restart or a.rebuild else load_state(state_path, key, say)

    # 2. test pad (a rebuild uses the one that worked, when there is one)
    pad_note, seed_pad = "none", None
    kept_pad = os.path.join(proj, "config", "test_pad.txt")
    if a.pad == "seed" and a.rebuild and os.path.isfile(kept_pad):
        seed_pad = kept_pad
        pad_note = "the recipe's own (config/test_pad.txt)"
    elif a.pad == "seed":
        seed_pad = os.path.join(proj, EXPORT_DIR, "pad_start-a.txt")
        with open(seed_pad, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(pad_seed(longest_run(a.final_secs, a.look_secs)))
        pad_note = "Start, then A, every %d s from %d s (%s)" % (PAD_EVERY, PAD_START,
                                                               os.path.basename(seed_pad))
    if seed_pad:
        env["RECOMP_PAD_SCRIPT"] = "@" + seed_pad
        say("test pad: %s" % seed_pad)
    env["RECOMP_GAME_DIR"] = game_dir

    rungs = st["rungs"]
    goal = GOALS[a.goal]
    best = st["best"]

    def keep_frame(src, label):
        """A rung's best frame, copied out of the logs a later rung may
        overwrite (a re-lift runs first_boot's round1 again)."""
        if not src or not os.path.isfile(src):
            return None
        dst = os.path.join(proj, EXPORT_DIR, "frames", label + ".bmp")
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(src, dst)
        return dst

    def finish(label, this):
        """Record a finished rung; keep it as the best when it got as far."""
        nonlocal best
        rungs.append({"rung": label, "verdict": this["verdict"], "exit": this["exit"],
                      "input": this["input"]})
        if best is None or RANK[this["verdict"]] >= RANK[best["verdict"]]:
            best = this
        st["best"] = best
        st["done"].append(label)
        if not a.rebuild:
            save_state(state_path, st)

    def done():
        return best is not None and RANK[best["verdict"]] >= RANK[goal]

    fb_out = os.path.join(proj, EXPORT_DIR, "first_boot.txt")

    def boot(label, final_secs, rounds):
        idle(label)
        code, m, frame, resp = first_boot_rung(py, sdk, proj, game_dir, xbe, rounds,
                                               final_secs, env, fb_out, say, left())
        v = verdict(m, resp) if find_exe(proj) else "no-build"
        say("%s: %s%s" % (label, v, input_note(resp)))
        finish(label, {"rung": label, "verdict": v, "metrics": m, "exit": code,
                       "frame": keep_frame(frame, label), "input": resp})
        return code

    if a.rebuild:
        # 3r. lift and build with the recipe's switches as they are: no probe.
        # The look run below is the test.
        idle("the rebuild")
        lim = left()
        code = lift_and_build(py, sdk, proj, xbe, env, os.path.join(proj, EXPORT_DIR,
                                                                    "rebuild.txt"),
                              say, None if lim is None else time.time() + lim)
        v = "no-run" if find_exe(proj) else "no-build"
        say("rebuild: %s" % ("built" if v == "no-run" else "no exe (exit %d): see %s"
                             % (code, os.path.join(proj, EXPORT_DIR, "rebuild.txt"))))
        finish("rebuild", {"rung": "rebuild", "verdict": v, "metrics": None, "exit": code,
                           "frame": None, "input": None})
        # a rebuild has done its job when it gets as far as the recipe's own run did
        was = str(rec.get("recipe_verdict") or rec.get("verdict") or "running")
        goal = VERDICTS[min(RANK.get(was, RANK["running"]), RANK["running"])]

    # 3. first_boot
    if not a.rebuild and "first_boot" not in st["done"]:
        st["lift_lock"] = guest_lock_on(env_switches(os.path.join(proj, "recomp.env")))
        boot("first_boot", a.final_secs, a.rounds)

    # 4. spin the ladder
    if not a.rebuild and not done() and best["verdict"] != "no-build" and not a.no_spin:
        for label, extra in LADDER:
            if label in st["done"]:
                continue
            if left() == 0:
                say("--max-hours %g reached: no more rungs" % a.max_hours)
                break
            exe = find_exe(proj)
            if not exe:
                break
            out = os.path.join(proj, EXPORT_DIR, "spin_" + label)
            shutil.rmtree(out, ignore_errors=True)
            os.makedirs(out)
            txt = os.path.join(out, "probe.txt")
            idle("spin " + label)
            code = run(py + ["tools.env_probe", exe, "--lock", "--env",
                             os.path.join(proj, "recomp.env"), "--logs",
                             os.path.join(out, "logs"), "--xbe", xbe] + extra,
                       proj, env, txt, say, left())
            m2 = last_metrics(read(txt))
            r2 = rung_response(m2, os.path.join(out, "logs"))
            v2 = verdict(m2, r2)
            say("spin %s: %s%s" % (label, v2, input_note(r2)))
            f2 = os.path.join(out, "logs", "best_frame.bmp")
            finish(label, {"rung": label, "verdict": v2, "metrics": m2, "exit": code,
                           "frame": keep_frame(f2, label), "input": r2})
            if code == TIMED_OUT:
                break
            # Re-lift when the lift must change: new functions found, or the
            # guest lock turned on (its loops need --back-edge-yield).
            seeds = seed_from_rung(py, sdk, proj, xbe, os.path.join(out, "logs"), env,
                                   os.path.join(out, "seed.txt"), say)
            now_lock = guest_lock_on(env_switches(os.path.join(proj, "recomp.env")))
            if (seeds or now_lock != st.get("lift_lock", False)) and st["relifts"] < RELIFTS:
                st["relifts"] += 1
                why = ("%d new seed(s)" % seeds if seeds else
                       "RECOMP_GUEST_LOCK now %s" % ("on" if now_lock else "off"))
                say("re-lift after %s: %s" % (label, why))
                st["lift_lock"] = now_lock
                fs = float(extra[extra.index("--final-secs") + 1])
                boot("relift-" + label, fs, 2)
            if done():
                break

    info = {
        "name": name, "when": datetime.datetime.now().isoformat(timespec="minutes"),
        "stamp": stamp, "verdict": best["verdict"], "best_rung": best["rung"],
        "metrics": best["metrics"], "rungs": rungs, "best_frame": best["frame"],
        "input": best.get("input"), "goal": a.goal,
        "switches": env_switches(os.path.join(proj, "recomp.env")),
        "sdk_commit": "%s (%s)" % (head, br), "pad": pad_note,
        "run_env": list(a.run_env), "project": proj, "xbe": os.path.basename(xbe),
        "xbe_sha256": xbe_sha, "rebuild": bool(a.rebuild),
    }
    if a.rebuild:
        info["goal"] = "as the recipe (%s)" % goal
        info["recipe_verdict"] = rec.get("recipe_verdict") or rec.get("verdict")

    # 5-7. package, look, pad ladder
    package_ok = True
    exe = find_exe(proj)
    pk = None
    if not a.no_package:
        if not exe:
            package_ok = False
        else:
            try:
                pk = info["package"] = make_package(proj, exe, name, info, a.run_env, say)
            except (OSError, RuntimeError) as exc:
                say("package failed: %s" % exc)
                package_ok = False
    if pk:
        dexe = os.path.join(pk["dir"], os.path.basename(exe))
        idle("the look run")
        lk = look(dexe, game_dir, env, a.look_secs, os.path.join(proj, EXPORT_DIR, "look"),
                  seed_pad)
        info["look"] = {k: v for k, v in lk.items() if k != "frames"}
        say("look run: %s, picture %s%s" % (lk["verdict"], lk["picture"]["kind"],
                                            input_note(lk["input"])))
        want = os.path.normcase(os.path.abspath(os.path.join(pk["dir"], "recomp.env")))
        if not lk["env_file"] or os.path.normcase(os.path.abspath(lk["env_file"])) != want:
            say("look run: the package's own recomp.env was not read (read: %s)"
                % lk["env_file"])
            package_ok = False
        if RANK[lk["verdict"]] < RANK["exited"]:
            say("look run: the packaged exe crashed or never ran")
            package_ok = False
        if lk["frames"] and RANK[lk["verdict"]] >= RANK[info["verdict"]]:
            info["best_frame"] = keep_frame(lk["frames"][-1], "look")
        if RANK[lk["verdict"]] > RANK[info["verdict"]]:
            info["verdict"], info["best_rung"] = lk["verdict"], "look run"
        info["hints"] = lk["hints"]
        responded = lk["verdict"] == "responds"
        # the pad ladder: other generic pads, when the presses got no answer
        if a.goal == "play" and seed_pad and not responded and not a.rebuild:
            info["pads"] = []
            for pname, what, _ in PADS[1:]:
                if left() == 0:
                    say("--max-hours %g reached: no more pads" % a.max_hours)
                    break
                pf = os.path.join(proj, EXPORT_DIR, "pad_%s.txt" % pname)
                with open(pf, "w", encoding="utf-8", newline="\n") as fh:
                    fh.write(pad_script(pname, a.look_secs))
                idle("pad " + pname)
                r = look(dexe, game_dir, env, a.look_secs,
                         os.path.join(proj, EXPORT_DIR, "look_" + pname), pf)
                info["pads"].append({"pad": pname, "verdict": r["verdict"],
                                     "input": r["input"],
                                     "press_change": r["picture"]["press_change"]})
                say("pad %s (%s): %s%s" % (pname, what, r["verdict"], input_note(r["input"])))
                if r["verdict"] == "responds":
                    seed_pad, responded = pf, True
                    info["verdict"], info["best_rung"] = "responds", "pad " + pname
                    info["pad"] = "%s (%s)" % (what, os.path.basename(pf))
                    if r["frames"]:
                        info["best_frame"] = keep_frame(r["frames"][-1], "pad_" + pname)
                    break
        if responded and os.path.abspath(seed_pad) != os.path.abspath(kept_pad):
            os.makedirs(os.path.dirname(kept_pad), exist_ok=True)
            shutil.copyfile(seed_pad, kept_pad)

    # 8. the launcher (compiled for this game, the verdict known), the report,
    # the package sealed, the export
    info["reached"] = RANK[info["verdict"]] >= RANK[goal]
    info["package_ok"] = package_ok if not a.no_package else None
    if pk:
        try:
            finish_package(pk, proj, info, sdk, env, not (a.no_launcher or a.rebuild), say)
        except (OSError, RuntimeError) as exc:
            say("package failed: %s" % exc)
            info["package_ok"] = package_ok = False
    files = write_results(info, proj, say)
    if pk and package_ok:
        try:
            seal_package(pk, proj, info, not a.no_zip, say)
        except (OSError, RuntimeError) as exc:
            say("package failed: %s" % exc)
            info["package_ok"] = package_ok = False
        files = write_results(info, proj, say)     # now with the zip's name
    branch = None
    if a.repo or not a.rebuild:      # a rebuild's project is a scratch copy of the recipe
        branch = export(info, proj, files, a.repo, a.push, say)
    info["branch"] = branch
    say("")
    say("RESULT: %s (best: %s), goal %s %s%s" % (
        info["verdict"], info["best_rung"], info["goal"],
        "reached" if info["reached"] else "not reached",
        "; branch " + branch if branch else ""))
    if pk:
        say("playable build: %s%s" % (pk["dir"],
                                      "" if package_ok else " (its check failed: see the report)"))
        if pk.get("launcher"):
            say("launcher: %s" % os.path.join(pk["dir"], pk["launcher"]))
    say("switches: %s" % (", ".join("%s=%s" % kv for kv in sorted(info["switches"].items()))
                          or "none"))
    say("report: %s" % os.path.join(proj, EXPORT_DIR, "report.md"))
    ok = info["reached"] and (package_ok or a.no_package)
    return (0 if ok else 3), info


if __name__ == "__main__":
    sys.exit(main())
