"""Tests for auto_recomp.py. Run: python3 -m pytest -q test-tools/auto_recomp

The end-to-end tests build a fake SDK: the real tools/first_boot.py, with every
tool it calls (and cmake) replaced by a stand-in that does what the real one
leaves behind. The fake env_probe plays a plan of runs, one per call, from
FAKE_PLAN, so each verdict path and the ladder can be walked without a game.
"""

from __future__ import annotations

import json
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import time
import zlib

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
REAL_SDK = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import auto_recomp as ar  # noqa: E402


# ---------------------------------------------------------------- units

FINAL = "final run, 150s: alive 150 files 40 lit 62 flips 900 threads 12, 30.0 fps"


def test_last_metrics_reads_the_final_run():
    m = ar.last_metrics("plain run: x\n" + FINAL + "\n")
    assert m == {"alive": 150, "files": 40, "lit": 62, "flips": 900, "threads": 12,
                 "crashed": False, "froze": False, "exit": "", "secs": 150.0, "fps": 30.0,
                 "log": "final.log"}


def test_last_metrics_takes_the_kept_sets_run_after_the_final_one():
    text = ("final run, 300s: alive 300 files 40 lit 62 flips 900 threads 12 FROZE, 3.0 fps\n"
            "Helped past the stall: RECOMP_PVIDEO=1\n"
            "The kept set's own run: late_1.log, alive 300 files 55 lit 70 flips 9000 threads 14\n")
    m = ar.last_metrics(text)
    assert (m["files"], m["froze"], m["secs"], m["fps"]) == (55, False, 300.0, None)
    assert m["log"] == "late_1.log"
    assert ar.verdict(m) == "running"


def test_last_metrics_none_without_a_whole_set_run():
    assert ar.last_metrics("plain run:     alive 30 files 3 lit 0 flips 0 threads 1\n") is None


@pytest.mark.parametrize("line,want", [
    (FINAL, "running"),
    ("final run, 150s: alive 150 files 40 lit 62 flips 900 threads 12 FROZE, 1.0 fps", "froze"),
    ("final run, 150s: alive 150 files 40 lit 2 flips 900 threads 12, 30.0 fps", "black"),
    ("final run, 150s: alive 150 files 40 lit 62 flips 0 threads 12, 0.0 fps", "black"),
    ("final run, 150s: alive 20 files 4 lit 0 flips 0 threads 2 CRASH (exit: 0xC0000005), 0.0 fps",
     "crash"),
    ("final run, 150s: alive 20 files 4 lit 50 flips 90 threads 2 (exit: HalReturnToFirmware 2),"
     " 1.0 fps", "exited"),
    ("final run, 150s: alive 60 files 4 lit 50 flips 90 threads 2, 1.0 fps", "exited"),
])
def test_verdict(line, want):
    assert ar.verdict(ar.last_metrics(line)) == want


def ok(name):
    return "  [FILE] %s (disp 1 opts 0x60 from 0x00012345) -> 0x00000000\n" % name


PAD = "  PAD: t=%d ms step %d (digital 0x10 analog 0x00)\n"


def test_input_response_counts_files_first_opened_after_the_first_press():
    log = (ok("d:\\a.bin") + ok("d:\\b.bin") + PAD % (45000, 0) + ok("d:\\a.bin")
           + ok("d:\\menu.bin") + PAD % (49000, 1) + ok("d:\\car.bin") + ok("d:\\car.bin")
           + "  [FILE] d:\\x.bin (disp 1) -> 0xC0000034 FAILED (win32 err=2)\n")
    assert ar.input_response(log) == (2, 2)
    assert ar.input_response(ok("d:\\a.bin")) == (0, 0)


def test_verdict_responds_only_when_running_with_enough_new_files():
    m = ar.last_metrics(FINAL)
    assert ar.verdict(m, (5, 3)) == "responds"
    assert ar.verdict(m, (5, 2)) == "running"
    froze = ar.last_metrics(FINAL.replace("threads 12", "threads 12 FROZE"))
    assert ar.verdict(froze, (5, 9)) == "froze"


def test_read_log_text_reads_utf16(tmp_path):
    p = tmp_path / "a.log"
    p.write_bytes((PAD % (1, 0)).encode("utf-16"))
    assert ar.input_response(ar.read_log_text(str(p))) == (1, 0)
    p.write_bytes((PAD % (1, 0)).encode("utf-16-le"))   # no BOM
    assert "PAD: t=1 ms" in ar.read_log_text(str(p))
    assert ar.read_log_text(str(tmp_path / "missing.log")) == ""


def test_parse_goal_play_needs_the_pad():
    with pytest.raises(SystemExit):
        ar.parse(["--game-dir", "x", "--goal", "play", "--pad", "none"])


def test_verdict_without_a_run():
    assert ar.verdict(None) == "no-run"


def test_pad_seed_is_late_alternating_and_fits_the_runtime():
    lines = ar.pad_seed(420).split()
    assert lines[:3] == ["45000:start", "49000:a", "53000:start"]
    assert int(lines[-1].split(":")[0]) <= 420000
    assert len(ar.pad_seed(100000).split()) == 250


def test_env_switches_skips_commented_lines(tmp_path):
    p = tmp_path / "recomp.env"
    p.write_text("# RECOMP_PB_EXEC=1\nRECOMP_FB_WINDOW=1\n  RECOMP_VBLANK = paced \nFOO=1\n")
    assert ar.env_switches(str(p)) == {"RECOMP_FB_WINDOW": "1", "RECOMP_VBLANK": "paced"}


def test_run_env_drops_shell_recomp_vars_and_adds_run_env():
    env = ar.run_env({"PATH": "x", "RECOMP_PB_EXEC": "1", "recomp_usb": "1"}, "/sdk",
                     ["RECOMP_HID=auto"])
    assert "RECOMP_PB_EXEC" not in env and "recomp_usb" not in env
    assert env["RECOMP_HID"] == "auto" and env["PYTHONPATH"] == "/sdk" and env["PATH"] == "x"


def bmp(path, w, h, bpp=24, top_down=False, color=(10, 20, 30)):
    bpx = bpp // 8
    row = (w * bpx + 3) & ~3
    rows = []                       # image order, top first; row y is color + y
    for y in range(h):
        c = (color[0] + y, color[1], color[2])
        px = bytes((c[2], c[1], c[0]) + ((0,) if bpx == 4 else ())) * w
        rows.append(px + b"\0" * (row - len(px)))
    data = b"".join(rows if top_down else rows[::-1])
    hdr = struct.pack("<2sIHHI", b"BM", 54 + len(data), 0, 0, 54)
    info = struct.pack("<IiiHHIIiiII", 40, w, -h if top_down else h, 1, bpp, 0, len(data),
                       0, 0, 0, 0)
    with open(path, "wb") as f:
        f.write(hdr + info + data)


def png_pixels(path):
    d = open(path, "rb").read()
    assert d[:8] == b"\x89PNG\r\n\x1a\n"
    w, h = struct.unpack(">II", d[16:24])
    idat = d[d.index(b"IDAT") + 4:d.index(b"IEND") - 8]
    raw = zlib.decompress(idat)
    return w, h, raw


@pytest.mark.parametrize("bpp,top_down,w", [(24, False, 5), (32, True, 3), (24, True, 640)])
def test_bmp_to_png(tmp_path, bpp, top_down, w):
    b, p = str(tmp_path / "a.bmp"), str(tmp_path / "a.png")
    bmp(b, w, 4, bpp, top_down)
    assert ar.bmp_to_png(b, p)
    pw, ph, raw = png_pixels(p)
    assert (pw, ph) == (w, 4)
    assert len(raw) == 4 * (1 + 3 * w)
    line = 1 + 3 * w
    assert [raw[y * line + 1] for y in range(4)] == [10, 11, 12, 13]   # top row first
    assert raw[1:4] == bytes((10, 20, 30)) and raw[-3:] == bytes((13, 20, 30))


def test_bmp_to_png_rejects_junk(tmp_path):
    j = tmp_path / "j.bmp"
    j.write_bytes(b"not a bmp at all" * 10)
    assert not ar.bmp_to_png(str(j), str(tmp_path / "j.png"))
    assert not ar.bmp_to_png(str(tmp_path / "missing.bmp"), str(tmp_path / "m.png"))
    b = str(tmp_path / "t.bmp")
    bmp(b, 8, 8)
    with open(b, "r+b") as f:
        f.truncate(80)                       # cut short: no crash, no PNG
    assert not ar.bmp_to_png(b, str(tmp_path / "t.png"))


def test_games_in_lists_only_folders_with_an_xbe(tmp_path):
    for n in ("B game", "a game", "empty"):
        (tmp_path / n).mkdir()
    (tmp_path / "B game" / "default.xbe").write_bytes(b"x")
    (tmp_path / "a game" / "default.xbe").write_bytes(b"x")
    assert [os.path.basename(g) for g in ar.games_in(str(tmp_path))] == ["a game", "B game"]
    assert ar.games_in(str(tmp_path / "nope")) == []


def test_parse_picks_from_a_folder_of_games(tmp_path):
    for n in ("one", "two"):
        (tmp_path / n).mkdir()
        (tmp_path / n / "default.xbe").write_bytes(b"x")
    answers = iter([str(tmp_path), "", "2"])
    a = ar.parse([], ask=lambda _: next(answers))
    assert a.game_dir.endswith("two") and a.repo is None
    a = ar.parse(["--game-dir", str(tmp_path), "--random"])
    assert os.path.basename(a.game_dir) in ("one", "two")
    with pytest.raises(SystemExit):
        ar.parse(["--game-dir", str(tmp_path)], ask=lambda _: "9")


def test_parse_rejects_bad_run_env():
    with pytest.raises(SystemExit):
        ar.parse(["--game-dir", "x", "--run-env", "RECOMP_HID"])


# ---------------------------------------------------------------- fake SDK

FAKE_TOOL = r'''
import json, os, sys
def plan():
    p = os.environ["FAKE_PLAN"]
    with open(p) as f:
        st = json.load(f)
    return p, st
'''

FAKE_ENV_PROBE = FAKE_TOOL + r'''
import struct
args = sys.argv[1:]
def opt(name, default=None):
    return args[args.index(name) + 1] if name in args else default
p, st = plan()
i = st.get("probe_calls", 0)
st["probe_calls"] = i + 1
st.setdefault("probe_env", []).append({k: v for k, v in os.environ.items() if k.startswith("RECOMP_")})
st.setdefault("probe_args", []).append(args)
run = st["runs"][min(i, len(st["runs"]) - 1)]
with open(p, "w") as f:
    json.dump(st, f)
logs = opt("--logs", "env_probe")
os.makedirs(logs, exist_ok=True)
fs = float(opt("--final-secs", "150"))
print("recomp.env: %s (0 switch(es) already on)" % opt("--env"))
print("plain run:     alive 30 files 3 lit 0 flips 0 threads 1")
alive = run.get("alive", fs)
print("final run, %gs: alive %d files %d lit %d flips %d threads 9%s%s%s, 1.0 fps" % (
    fs, alive, run.get("files", 10), run.get("lit", 50), run.get("flips", 100),
    " CRASH" if run.get("crash") else "", " FROZE" if run.get("froze") else "",
    " (exit: %s)" % run["exit"] if run.get("exit") else ""))
logname = run.get("kept_log", "final.log")
if run.get("kept_log"):
    print("Helped past the stall: RECOMP_USB=1")
    print("The kept set's own run: %s, alive %d files 99 lit 60 flips 500 threads 9" % (logname, alive))
with open(os.path.join(logs, logname), "w") as f:
    if run.get("icall"):
        f.write("[ICALL] Failed to resolve VA 0x00123450 (total calls: 1)\n")
    f.write("  [FILE] d:\\boot.bin (disp 1 opts 0x60 from 0x00012345) -> 0x00000000\n")
    if run.get("presses"):
        f.write("  PAD: t=45000 ms step 0 (digital 0x10 analog 0x00)\n")
        for n in range(run.get("new_files", 0)):
            f.write("  [FILE] d:\\level%d.bin (disp 1 opts 0x60 from 0x00012345) -> 0x00000000\n" % n)
if run.get("frame", True):
    w, h = 4, 2
    data = (b"\x40\x80\xc0" * w + b"\0" * 0) * h
    data = b"".join(b"\x40\x80\xc0" * w for _ in range(h))
    with open(os.path.join(logs, "best_frame.bmp"), "wb") as f:
        f.write(struct.pack("<2sIHHI", b"BM", 54 + len(data), 0, 0, 54)
                + struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, len(data), 0, 0, 0, 0) + data)
lock = run.get("lock", [])
if lock and "--lock" in args:
    with open(opt("--env"), "a") as f:
        for kv in lock:
            f.write("# env_probe: fake\n%s\n" % kv)
    print("Helped: %s" % ", ".join(lock))
sys.exit(run.get("code", 0))
'''

FAKE_NEW_GAME = r'''
import os, sys
d = sys.argv[1]
if os.path.exists(d) and not os.path.isfile(os.path.join(d, "CMakeLists.txt")):
    print("%s exists but is not a templates/new-game project" % d); sys.exit(1)
os.makedirs(os.path.join(d, "src"), exist_ok=True)
open(os.path.join(d, "CMakeLists.txt"), "w").write("# fake\n")
open(os.path.join(d, "src", "main.c"), "w").write("/* fake */\n")
if not os.path.exists(os.path.join(d, "recomp.env")):
    open(os.path.join(d, "recomp.env"), "w").write("# RECOMP_PB_EXEC=1\nRECOMP_FB_WINDOW=1\n")
print("copied templates/new-game to %s" % d)
'''

FAKE_BUILD_WATCH = FAKE_TOOL + r'''
import shutil
p, st = plan()
if not st.get("no_exe"):
    d = os.path.join(sys.argv[1], "build", "Release")
    os.makedirs(d, exist_ok=True)
    shutil.copy2(os.environ["FAKE_GAME_SRC"], os.path.join(d, "game.exe"))
    open(os.path.join(d, "game.pdb"), "w").write("pdb")
st["builds"] = st.get("builds", 0) + 1
json.dump(st, open(p, "w"))
'''

FAKE_RECOMP = FAKE_TOOL + r'''
p, st = plan()
st.setdefault("lifts", []).append(sys.argv[1:])
json.dump(st, open(p, "w"))
'''

FAKE_SEED = FAKE_TOOL + r'''
args = sys.argv[1:]
seeds = args[args.index("--seeds") + 1]
p, st = plan()
n = st.get("seed_calls", 0)
st["seed_calls"] = n + 1
json.dump(st, open(p, "w"))
added = 1 if n < st.get("seed_adds", 0) else 0
old = json.load(open(seeds)) if os.path.exists(seeds) else []
new = old + ["0x%08X" % (0x123450 + n)] * added
json.dump(new, open(seeds, "w"))
print("seeds: %d (+%d) -> %s" % (len(new), added, seeds))
'''

# The "exe" first_boot builds: a script that acts like a game run for the look
# run, from the plan's "looks" (one per run): [ENV], [GPU] reports with a frame
# each (RECOMP_FB_DUMP), the test pad's first press and the files it opens.
FAKE_GAME = r'''
import json, os, struct, sys, time
p = os.environ["FAKE_PLAN"]
st = json.load(open(p))
i = st.get("look_calls", 0)
st["look_calls"] = i + 1
looks = st.get("looks") or [{}]
L = looks[min(i, len(looks) - 1)]
st.setdefault("look_env", []).append({k: v for k, v in os.environ.items() if k.startswith("RECOMP_")})
st.setdefault("look_cwd", []).append(os.getcwd())
json.dump(st, open(p, "w"))
here = os.path.dirname(os.path.abspath(sys.argv[0]))
envf = os.path.join(here, "recomp.env")
if not L.get("no_env") and os.path.exists(envf):
    print("[ENV] switches from %s" % envf)
prefix = os.environ.get("RECOMP_FB_DUMP")
pad = os.environ.get("RECOMP_PAD_SCRIPT", "")
frames, press_at = L.get("frames", 5), L.get("press_at", 2)
answer = L.get("answers")          # the pad file names that get an answer (None: any)
presses = L.get("presses") and pad and (answer is None or any(a in pad for a in answer))

def frame(n, grey):
    w, h = 8, 8
    data = bytes([grey, grey, grey]) * w * h
    with open("%s%05d.bmp" % (prefix, n), "wb") as f:
        f.write(struct.pack("<2sIHHI", b"BM", 54 + len(data), 0, 0, 54)
                + struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, len(data), 0, 0, 0, 0) + data)

flips, pressed = 0, False
for n in range(frames):
    if pad and n == press_at:
        print("  PAD: t=45000 ms step 0 (digital 0x10 analog 0x00)")
        pressed = True
        if presses:
            for k in range(L.get("new_files", 4)):
                print("  [FILE] d:\\menu%d.bin (disp 1 opts 0x60 from 0x00012345) -> 0x00000000" % k)
    if not (L.get("froze") and n >= frames - 2):
        flips += 100
    print("[GPU] 60.00 fps (%d flips); longest frame 20 ms" % flips)
    if L.get("black"):
        grey = 0
    elif L.get("still"):
        grey = 200 if (pressed and presses and L.get("change", True)) else 100
    else:
        grey = 40 + 40 * n % 200
    if prefix:
        frame(n, grey)
sys.stdout.flush()
if L.get("crash"):
    sys.exit(3)
if L.get("exit"):
    print("[EXIT] HalReturnToFirmware 2")
    sys.stdout.flush()
time.sleep(60)
'''

FAKE_ANALYSIS = r'''
import json, sys
a = sys.argv[1:]
if "--json" in a:
    json.dump({}, open(a[a.index("--json") + 1], "w"))
'''

FAKE_SETUP = r'''
import os, sys
print("FAIL  fake check" if os.environ.get("FAKE_SETUP_FAIL") else "PASS  fake check")
sys.exit(1 if os.environ.get("FAKE_SETUP_FAIL") else 0)
'''


def module(root, name, body):
    d = os.path.join(root, "tools", name)
    os.makedirs(d, exist_ok=True)
    open(os.path.join(d, "__init__.py"), "w").close()
    with open(os.path.join(d, "__main__.py"), "w") as f:
        f.write(body)


@pytest.fixture(autouse=True)
def quiet_pc(monkeypatch):
    """No other builds or games on the test machine, and no real waits."""
    monkeypatch.setattr(ar, "PROCESS_LIST", lambda: [])
    monkeypatch.setattr(ar, "SLEEP", lambda s: None)


@pytest.fixture
def sdk(tmp_path, monkeypatch):
    if os.name == "nt":
        pytest.skip("the fake SDK's cmake and game are POSIX scripts; the PC run covers Windows")
    root = tmp_path / "sdk"
    (root / "tools").mkdir(parents=True)
    (root / "tools" / "__init__.py").write_text("")
    shutil.copy(os.path.join(REAL_SDK, "tools", "first_boot.py"), root / "tools" / "first_boot.py")
    (root / "tools" / "env_probe.py").write_text(FAKE_ENV_PROBE)
    (root / "tools" / "new_game.py").write_text(FAKE_NEW_GAME)
    (root / "tools" / "setup_check.py").write_text(FAKE_SETUP)
    module(str(root), "build_watch", FAKE_BUILD_WATCH)
    module(str(root), "recomp", FAKE_RECOMP)
    module(str(root), "seed_from_log", FAKE_SEED)
    for n in ("xbe_parser", "disasm", "func_id", "abi_analysis"):
        module(str(root), n, FAKE_ANALYSIS)
    os.makedirs(root / "tools" / "disasm" / "output")
    bindir = tmp_path / "bin"
    bindir.mkdir()
    cm = bindir / "cmake"
    cm.write_text("#!/bin/sh\nexit 0\n")
    cm.chmod(0o755)
    monkeypatch.setenv("PATH", str(bindir) + os.pathsep + os.environ["PATH"])
    gsrc = tmp_path / "fake_game.py"
    gsrc.write_text("#!%s -u\n" % sys.executable + FAKE_GAME)
    gsrc.chmod(0o755)
    monkeypatch.setenv("FAKE_GAME_SRC", str(gsrc))
    subprocess.run(["git", "init", "-q", str(root)], check=True)
    for a in (("config", "user.email", "t@t"), ("config", "user.name", "t"), ("add", "-A"),
              ("commit", "-q", "-m", "sdk")):
        subprocess.run(["git", "-C", str(root)] + list(a), check=True)
    game = tmp_path / "games" / "Some Game"
    game.mkdir(parents=True)
    (game / "default.xbe").write_bytes(b"XBEH")
    return {"root": str(root), "game": str(game), "tmp": tmp_path}


def go(sdk, monkeypatch, runs, *extra, **plan):
    """main() on the fake SDK. The package and look run are off unless
    package=True; --look-secs is short."""
    package = plan.pop("package", False)
    launcher = plan.pop("launcher", False)
    planf = sdk["tmp"] / "plan.json"
    planf.write_text(json.dumps(dict(plan, runs=runs)))
    monkeypatch.setenv("FAKE_PLAN", str(planf))
    args = ["--sdk", sdk["root"], "--game-dir", sdk["game"], "--work",
            str(sdk["tmp"] / "work"), "--look-secs", "1.5"]
    if not package:
        args.append("--no-package")
    if not launcher:
        args.append("--no-launcher")
    code = ar.main(args + list(extra))
    return code, json.loads(planf.read_text()), sdk["tmp"] / "work" / "some-game"


def summary(proj):
    return json.loads((proj / "auto_recomp" / "summary.json").read_text())


def test_e2e_running_on_first_boot_stops_there(sdk, monkeypatch):
    code, st, proj = go(sdk, monkeypatch, [{"lock": ["RECOMP_PB_EXEC=1"]}])
    assert code == 0
    assert st["probe_calls"] == 1                    # no ladder
    s = summary(proj)
    assert s["verdict"] == "running" and s["best_rung"] == "first_boot"
    assert s["switches"] == {"RECOMP_FB_WINDOW": "1", "RECOMP_PB_EXEC": "1"}
    assert (proj / "auto_recomp" / "best_frame.png").exists()
    assert (proj / "auto_recomp" / MARK).exists()
    assert not os.path.exists(os.path.join(sdk["root"], ar.LOCK))
    # the test pad reached the probe, with the game dir
    env = st["probe_env"][0]
    assert env["RECOMP_PAD_SCRIPT"].startswith("@") and env["RECOMP_GAME_DIR"] == sdk["game"]
    assert "RESULT: running" in (proj / "auto_recomp" / "auto_recomp.log").read_text()


MARK = ar.MARKER


def test_e2e_shell_recomp_vars_do_not_reach_the_game(sdk, monkeypatch):
    monkeypatch.setenv("RECOMP_PB_EXEC", "1")
    code, st, proj = go(sdk, monkeypatch, [{}], "--pad", "none", "--run-env", "RECOMP_HID=auto")
    env = st["probe_env"][0]
    assert "RECOMP_PB_EXEC" not in env and "RECOMP_PAD_SCRIPT" not in env
    assert env["RECOMP_HID"] == "auto"
    assert "RECOMP_HID" not in summary(proj)["switches"]


def test_e2e_froze_climbs_the_ladder_until_running(sdk, monkeypatch):
    runs = [{"froze": True}, {"froze": True, "lock": ["RECOMP_PVIDEO=1"]},
            {"lock": ["RECOMP_D3D_CAUGHT_UP_FILL=1"]}]
    code, st, proj = go(sdk, monkeypatch, runs)
    assert code == 0 and st["probe_calls"] == 3
    s = summary(proj)
    assert [r["rung"] for r in s["rungs"]] == ["first_boot", "long", "slow-loader"]
    assert s["best_rung"] == "slow-loader"
    assert s["switches"]["RECOMP_PVIDEO"] == "1"
    assert "--final-secs" in st["probe_args"][2] and "420" in st["probe_args"][2]


def test_e2e_ladder_runs_out_keeps_the_best_rung(sdk, monkeypatch):
    runs = [{"crash": True, "alive": 10}, {"froze": True}, {"lit": 0}]
    code, st, proj = go(sdk, monkeypatch, runs)
    assert code == 3
    s = summary(proj)
    assert (s["verdict"], s["best_rung"]) == ("froze", "long")
    assert s["best_frame"].endswith(os.path.join("frames", "long.bmp"))


def test_e2e_no_spin(sdk, monkeypatch):
    code, st, proj = go(sdk, monkeypatch, [{"froze": True}], "--no-spin")
    assert code == 3 and st["probe_calls"] == 1


def test_e2e_no_exe(sdk, monkeypatch):
    code, st, proj = go(sdk, monkeypatch, [{}], no_exe=True)
    assert code == 3
    assert summary(proj)["verdict"] == "no-build"
    assert st.get("probe_calls", 0) == 0


def test_e2e_seeds_from_a_spin_rung_send_it_back_to_first_boot(sdk, monkeypatch):
    runs = [{"froze": True}, {"froze": True, "icall": True}, {}, {}]
    code, st, proj = go(sdk, monkeypatch, runs, seed_adds=1)
    s = summary(proj)
    assert [r["rung"] for r in s["rungs"]][:3] == ["first_boot", "long", "relift-long"]
    assert s["verdict"] == "running" and s["best_rung"] == "relift-long"
    assert code == 0
    seeds = json.loads((proj / "config" / "seed_functions.json").read_text())
    assert seeds


def test_e2e_guest_lock_locked_by_a_rung_relifts_with_back_edge_yield(sdk, monkeypatch):
    runs = [{"froze": True}, {"froze": True, "lock": ["RECOMP_GUEST_LOCK=1"]}, {}]
    code, st, proj = go(sdk, monkeypatch, runs)
    assert code == 0
    assert "--back-edge-yield" not in st["lifts"][0]
    assert "--back-edge-yield" in st["lifts"][-1]
    assert summary(proj)["best_rung"] == "relift-long"


def test_e2e_rerun_reuses_the_project_and_fresh_rebuilds_it(sdk, monkeypatch):
    go(sdk, monkeypatch, [{"lock": ["RECOMP_PB_EXEC=1"]}])
    code, st, proj = go(sdk, monkeypatch, [{}])
    assert summary(proj)["switches"]["RECOMP_PB_EXEC"] == "1"     # carried on
    code, st, proj = go(sdk, monkeypatch, [{}], "--fresh")
    assert "RECOMP_PB_EXEC" not in summary(proj)["switches"]


def test_e2e_fresh_refuses_a_project_it_did_not_make(sdk, monkeypatch, tmp_path):
    mine = tmp_path / "hand-made"
    (mine / "src").mkdir(parents=True)
    (mine / "CMakeLists.txt").write_text("x")
    (mine / "src" / "main.c").write_text("x")
    code, st, proj = go(sdk, monkeypatch, [{}], "--project", str(mine), "--fresh")
    assert code == 2 and mine.exists()
    # reused without --fresh, but never marked as auto_recomp's own
    code, st, proj = go(sdk, monkeypatch, [{}], "--project", str(mine))
    assert code == 0 and not (mine / "auto_recomp" / MARK).exists()


def test_e2e_setup_check_fail_stops_before_anything(sdk, monkeypatch):
    monkeypatch.setenv("FAKE_SETUP_FAIL", "1")
    code, st, proj = go(sdk, monkeypatch, [{}])
    assert code == 2 and not proj.exists()
    assert not os.path.exists(os.path.join(sdk["root"], ar.LOCK))


def test_e2e_lock_stops_a_second_run(sdk, monkeypatch):
    with open(os.path.join(sdk["root"], ar.LOCK), "w") as f:
        f.write("%d 2026-12-20T18:00\n" % os.getppid())       # a live process
    code, st, proj = go(sdk, monkeypatch, [{}])
    assert code == 2 and st.get("probe_calls", 0) == 0


def git(repo, *a):
    return subprocess.run(["git", "-C", str(repo)] + list(a), check=True,
                          capture_output=True, text=True).stdout.strip()


def make_repo(path, files):
    path.mkdir(parents=True)
    git(path, "init", "-q", "-b", "main")
    git(path, "config", "user.email", "t@t")
    git(path, "config", "user.name", "t")
    for k, v in files.items():
        (path / k).write_text(v)
    git(path, "add", "-A")
    git(path, "commit", "-q", "-m", "init")


def test_e2e_export_commits_on_a_branch_and_leaves_the_checkout_alone(sdk, monkeypatch, tmp_path):
    repo = tmp_path / "game-repo"
    make_repo(repo, {"recomp.env": "RECOMP_HAND=1\n", "README.md": "x\n"})
    (repo / "recomp.env").write_text("RECOMP_HAND=2  # uncommitted work\n")
    code, st, proj = go(sdk, monkeypatch, [{"lock": ["RECOMP_PB_EXEC=1"]}], "--repo", str(repo))
    assert code == 0
    assert git(repo, "rev-parse", "--abbrev-ref", "HEAD") == "main"
    assert (repo / "recomp.env").read_text() == "RECOMP_HAND=2  # uncommitted work\n"
    branches = git(repo, "branch", "--list", "auto-recomp/*").split()
    assert len(branches) == 1
    b = branches[0]
    names = git(repo, "show", "--name-only", "--format=", b).split()
    assert sorted(names) == ["auto_recomp/best_frame.png", "auto_recomp/report.md",
                             "auto_recomp/summary.json", "recomp.env"]
    assert "RECOMP_PB_EXEC=1" in git(repo, "show", b + ":recomp.env")
    assert git(repo, "log", "-1", "--format=%s", b).startswith("auto_recomp: Some Game")
    assert git(repo, "worktree", "list").count("\n") == 0       # worktree gone
    # a second export the same minute gets its own branch
    go(sdk, monkeypatch, [{}], "--repo", str(repo))
    assert len(git(repo, "branch", "--list", "auto-recomp/*").split()) == 2


def test_e2e_export_into_a_plain_folder_backs_up(sdk, monkeypatch, tmp_path):
    repo = tmp_path / "plain"
    repo.mkdir()
    (repo / "recomp.env").write_text("RECOMP_HAND=1\n")
    code, st, proj = go(sdk, monkeypatch, [{}], "--repo", str(repo))
    assert code == 0
    baks = [p for p in os.listdir(repo) if p.startswith("recomp.env.bak-")]
    assert len(baks) == 1 and (repo / baks[0]).read_text() == "RECOMP_HAND=1\n"
    assert (repo / "auto_recomp" / "report.md").exists()


def test_e2e_export_into_the_project_when_it_is_a_git_repo(sdk, monkeypatch, tmp_path):
    # first run makes the project; make it a repo (as new_game --fork does), rerun
    code, st, proj = go(sdk, monkeypatch, [{}])
    git(proj, "init", "-q", "-b", "main")
    git(proj, "config", "user.email", "t@t")
    git(proj, "config", "user.name", "t")
    git(proj, "add", "CMakeLists.txt")
    git(proj, "commit", "-q", "-m", "init")
    code, st, proj = go(sdk, monkeypatch, [{"lock": ["RECOMP_VBLANK=1"]}], "--restart")
    b = git(proj, "branch", "--list", "auto-recomp/*").split()[0]
    assert "RECOMP_VBLANK=1" in git(proj, "show", b + ":recomp.env")
    assert git(proj, "rev-parse", "--abbrev-ref", "HEAD") == "main"


def test_e2e_export_push(sdk, monkeypatch, tmp_path):
    origin = tmp_path / "origin.git"
    subprocess.run(["git", "init", "-q", "--bare", str(origin)], check=True)
    repo = tmp_path / "game-repo"
    make_repo(repo, {"README.md": "x\n"})
    git(repo, "remote", "add", "origin", str(origin))
    code, st, proj = go(sdk, monkeypatch, [{}], "--repo", str(repo), "--push")
    assert git(origin, "branch", "--list", "auto-recomp/*")


def test_e2e_export_needs_no_git_identity(sdk, monkeypatch, tmp_path):
    repo = tmp_path / "anon"
    make_repo(repo, {"README.md": "x\n"})
    git(repo, "config", "--unset", "user.email")
    git(repo, "config", "--unset", "user.name")
    monkeypatch.setenv("HOME", str(tmp_path))          # no global identity either
    monkeypatch.setenv("GIT_CONFIG_NOSYSTEM", "1")
    code, st, proj = go(sdk, monkeypatch, [{}], "--repo", str(repo))
    b = git(repo, "branch", "--list", "auto-recomp/*").split()[0]
    assert git(repo, "log", "-1", "--format=%an", b) == "auto_recomp"


def test_e2e_failed_commit_leaves_no_branch(sdk, monkeypatch, tmp_path):
    repo = tmp_path / "hooked"
    make_repo(repo, {"README.md": "x\n"})
    hook = repo / ".git" / "hooks" / "pre-commit"
    hook.write_text("#!/bin/sh\nexit 1\n")
    hook.chmod(0o755)
    code, st, proj = go(sdk, monkeypatch, [{}], "--repo", str(repo))
    assert git(repo, "branch", "--list", "auto-recomp/*") == ""
    assert "export: commit failed" in (proj / "auto_recomp" / "auto_recomp.log").read_text()


def test_e2e_goal_play_climbs_past_running_until_the_presses_load_files(sdk, monkeypatch):
    runs = [{"presses": True, "new_files": 1}, {"presses": True, "new_files": 0},
            {"presses": True, "new_files": 6, "kept_log": "late_3.log"}]
    code, st, proj = go(sdk, monkeypatch, runs, "--goal", "play")
    assert code == 0
    s = summary(proj)
    assert [r["verdict"] for r in s["rungs"]] == ["running", "running", "responds"]
    assert (s["verdict"], s["best_rung"], s["input"]) == ("responds", "slow-loader", [1, 6])
    rep = (proj / "auto_recomp" / "report.md").read_text()
    assert "| slow-loader | responds | 0 | 1 | 6 |" in rep


def test_e2e_goal_title_stops_at_running_and_still_reports_presses(sdk, monkeypatch):
    code, st, proj = go(sdk, monkeypatch, [{"presses": True, "new_files": 1}])
    assert code == 0 and st["probe_calls"] == 1
    assert summary(proj)["input"] == [1, 1]


def test_e2e_goal_play_not_reached_exits_3(sdk, monkeypatch):
    code, st, proj = go(sdk, monkeypatch, [{"presses": True}], "--goal", "play")
    assert code == 3 and st["probe_calls"] == 3
    assert summary(proj)["verdict"] == "running"


def test_e2e_relift_reads_its_own_rounds_not_ones_left_from_before(sdk, monkeypatch):
    # first_boot goes 3 rounds (two of them find a seed); the ladder locks
    # the guest lock, so a re-lift runs rounds 1-2 again and stops at round 1:
    # round 2 and 3 on disk are the old ones and must not be read.
    runs = [{"froze": True, "icall": True}, {"froze": True, "icall": True},
            {"crash": True, "alive": 5},
            {"froze": True, "lock": ["RECOMP_GUEST_LOCK=1"]}, {}]
    code, st, proj = go(sdk, monkeypatch, runs, seed_adds=2)
    s = summary(proj)
    assert [r["rung"] for r in s["rungs"]][:3] == ["first_boot", "long", "relift-long"]
    assert s["rungs"][0]["verdict"] == "crash"
    assert (s["verdict"], s["best_rung"]) == ("running", "relift-long")
    assert (proj / "first_boot" / "round3").exists()       # the stale round is there


def test_e2e_best_frame_survives_a_relift_that_overwrites_its_round(sdk, monkeypatch):
    runs = [{"froze": True}, {"lit": 0, "lock": ["RECOMP_GUEST_LOCK=1"]},
            {"crash": True, "alive": 3, "frame": False}, {"lit": 0}]
    code, st, proj = go(sdk, monkeypatch, runs)
    s = summary(proj)
    assert (s["verdict"], s["best_rung"]) == ("froze", "first_boot")
    assert s["best_frame"].endswith(os.path.join("frames", "first_boot.bmp"))
    assert os.path.isfile(s["best_frame"])
    assert (proj / "auto_recomp" / "best_frame.png").exists()


def test_e2e_max_hours_stops_a_running_rung_and_the_ladder(sdk, monkeypatch):
    code, st, proj = go(sdk, monkeypatch, [{"froze": True}], "--max-hours", "0.0000001")
    s = summary(proj)
    assert code == 3 and st.get("probe_calls", 0) == 0
    assert [(r["rung"], r["exit"]) for r in s["rungs"]] == [("first_boot", ar.TIMED_OUT)]


def test_e2e_exports_slow_chunks(sdk, monkeypatch, tmp_path):
    repo = tmp_path / "r"
    make_repo(repo, {"README.md": "x\n"})
    go(sdk, monkeypatch, [{}])                                 # make the project
    (sdk["tmp"] / "work" / "some-game" / "slow_chunks.txt").write_text("recomp_0012.c\n")
    code, st, proj = go(sdk, monkeypatch, [{}], "--repo", str(repo))
    b = git(repo, "branch", "--list", "auto-recomp/*").split()[0]
    assert "recomp_0012.c" in git(repo, "show", b + ":slow_chunks.txt")


# ---------------------------------------------------------------- package, launcher, rebuild

FAKE_CARGO = r"""
import json, os, sys
calls = os.environ["FAKE_CARGO_CALLS"]
with open(calls, "a") as f:
    f.write(" ".join(sys.argv[1:]) + "\n")
if os.environ.get("FAKE_CARGO_FAIL"):
    print("error: could not compile"); sys.exit(101)
gj = json.load(open(os.environ["AR_GAME_JSON"]))
out = os.path.join(os.environ["CARGO_TARGET_DIR"], "release")
os.makedirs(out, exist_ok=True)
with open(os.path.join(out, "recomp-launcher"), "w") as f:
    json.dump(gj, f)
"""


@pytest.fixture
def cargo(sdk, monkeypatch):
    """A fake cargo first on PATH: its 'launcher' is the game JSON it was given."""
    c = sdk["tmp"] / "bin" / "cargo"
    c.write_text("#!%s\n" % sys.executable + FAKE_CARGO)
    c.chmod(0o755)
    calls = sdk["tmp"] / "cargo_calls.txt"
    monkeypatch.setenv("FAKE_CARGO_CALLS", str(calls))
    return calls


def pkg_files(d):
    return sorted(os.path.relpath(os.path.join(r, f), d).replace(os.sep, "/")
                  for r, _, fs in os.walk(d) for f in fs)


def test_copy_recipe_skips_lifted_code_builds_and_game_files(tmp_path):
    proj = tmp_path / "p"
    for rel in ("CMakeLists.txt", "recomp.env", "src/main.c", "src/game_hooks.h",
                "config/seed_functions.json", "config/test_pad.txt", "slow_chunks.txt",
                ".gitignore", "src/recomp/gen/recomp_0001.c", "src/recomp/recomp_funcs.h",
                "build/Release/game.exe", "build/x.c", "first_boot/round1/probe.txt",
                "game/default.xbe", "auto_recomp/report.md", "dist/x/recomp.env",
                "assets/intro.xmv", "assets/notes.txt", "src/blob.bin", ".git/config"):
        f = proj / rel
        f.parent.mkdir(parents=True, exist_ok=True)
        f.write_text("x")
    got = ar.copy_recipe(str(proj), str(tmp_path / "r"))
    assert sorted(got) == pkg_files(tmp_path / "r")
    assert sorted(got) == [".gitignore", "CMakeLists.txt", "assets/notes.txt",
                           "config/seed_functions.json", "config/test_pad.txt", "recomp.env",
                           "slow_chunks.txt", "src/game_hooks.h", "src/main.c"]


def test_check_package_refuses_game_files(tmp_path):
    d = tmp_path / "pkg"
    (d / "rebuild").mkdir(parents=True)
    (d / "game.exe").write_text("x")
    pk = ar.check_package({"dir": str(d)})
    assert pk["files"] == ["game.exe"] and pk["bytes"] == 1
    (d / "rebuild" / "Default.XBE").write_text("x")
    with pytest.raises(RuntimeError):
        ar.check_package({"dir": str(d)})
    assert not d.exists()


def test_launcher_name_drops_characters_windows_refuses():
    assert ar.launcher_name('Some: "Game"?').startswith("Some Game Launcher")


def test_e2e_package_has_the_build_the_recipe_and_no_game(sdk, monkeypatch):
    code, st, proj = go(sdk, monkeypatch, [{"lock": ["RECOMP_PB_EXEC=1"]}], package=True)
    assert code == 0
    d = proj / "dist" / "some-game"
    files = pkg_files(d)
    for want in ("game.exe", "game.pdb", "recomp.env", "host.env", "play.bat", "README.txt",
                 "rebuild/auto_recomp.py", "rebuild/recipe/CMakeLists.txt",
                 "rebuild/recipe/src/main.c", "rebuild/recipe/recomp.env",
                 "rebuild/recipe/auto_recomp/report.md",
                 "rebuild/recipe/auto_recomp/summary.json"):
        assert want in files, want
    assert not [f for f in files if f.startswith(("rebuild/recipe/build/",
                                                   "rebuild/recipe/first_boot/",
                                                   "rebuild/recipe/src/recomp/"))]
    assert not [f for f in files if f.lower().endswith(".xbe")]
    assert "RECOMP_PB_EXEC=1" in (d / "recomp.env").read_text()
    assert (d / "rebuild" / "auto_recomp.py").read_bytes() == open(ar.__file__, "rb").read()
    assert b"\r\n" in (d / "play.bat").read_bytes() and b"\r\n" in (d / "host.env").read_bytes()
    assert "game.exe" in (d / "play.bat").read_text()
    assert "Start play.bat." in (d / "README.txt").read_text()
    rs = json.loads((d / "rebuild" / "recipe" / "auto_recomp" / "summary.json").read_text())
    assert rs["name"] == "Some Game" and rs["verdict"] == "running"
    assert rs["xbe_sha256"] == ar.file_sha256(os.path.join(sdk["game"], "default.xbe"))
    s = summary(proj)
    assert s["package_ok"] is True and s["look"]["verdict"] == "running"
    assert os.path.samefile(s["look"]["env_file"], d / "recomp.env")
    z = s["package"]["zip"]
    import zipfile
    names = zipfile.ZipFile(z).namelist()
    assert "some-game/game.exe" in names
    assert "some-game/rebuild/recipe/auto_recomp/summary.json" in names
    # the look run started the packaged exe from its own folder
    assert st["look_cwd"] == [str(d)]


def test_e2e_package_that_does_not_read_its_recomp_env_fails(sdk, monkeypatch):
    code, st, proj = go(sdk, monkeypatch, [{}], package=True, looks=[{"no_env": True}])
    assert code == 3
    s = summary(proj)
    assert s["package_ok"] is False and s["verdict"] == "running"
    assert not list((proj / "dist").glob("*.zip"))           # not sealed


def test_e2e_launcher_is_compiled_with_the_game_baked_in(sdk, monkeypatch, cargo):
    code, st, proj = go(sdk, monkeypatch, [{"lock": ["RECOMP_PB_EXEC=1"]}], package=True,
                        launcher=True)
    assert code == 0
    d = proj / "dist" / "some-game"
    exe = d / ar.launcher_name("Some Game")
    gj = json.loads(exe.read_text())
    assert gj["name"] == "Some Game" and gj["slug"] == "some-game" and gj["exe"] == "game.exe"
    assert gj["verdict"] == "running"
    assert "RECOMP_PB_EXEC=1" in gj["recomp_env"]
    assert gj["sdk_commit"] == git(sdk["root"], "rev-parse", "HEAD")
    assert gj["xbe_sha256"] == ar.file_sha256(os.path.join(sdk["game"], "default.xbe"))
    assert json.loads((d / "rebuild" / "game.json").read_text()) == gj
    assert ar.launcher_name("Some Game") in (d / "README.txt").read_text()
    assert "--release" in cargo.read_text()
    assert summary(proj)["package"]["launcher"] == ar.launcher_name("Some Game")


def test_e2e_no_cargo_or_a_failed_build_still_packages(sdk, monkeypatch, cargo):
    monkeypatch.setenv("FAKE_CARGO_FAIL", "1")
    code, st, proj = go(sdk, monkeypatch, [{}], package=True, launcher=True)
    assert code == 0
    d = proj / "dist" / "some-game"
    assert not (d / ar.launcher_name("Some Game")).exists()
    assert (d / "play.bat").exists() and "Start play.bat." in (d / "README.txt").read_text()
    monkeypatch.setattr(ar.shutil, "which", lambda n: None)
    code, st, proj = go(sdk, monkeypatch, [{}], "--restart", package=True, launcher=True)
    assert code == 0 and cargo.read_text().count("\n") == 1   # not called again


def player_copy(sdk, proj, tmp_path, folder="My Copy"):
    """What the launcher does before a rebuild: the recipe into a work
    folder, the package's recomp.env over it; the player's own game folder."""
    d = proj / "dist" / "some-game"
    work = tmp_path / "player" / "work" / "some-game"
    shutil.copytree(d / "rebuild" / "recipe", work)
    shutil.copyfile(d / "recomp.env", work / "recomp.env")
    mine = tmp_path / "player" / folder
    shutil.copytree(sdk["game"], mine)
    return work, mine


def rebuild(sdk, work, mine, *extra):
    return ar.main(["--sdk", sdk["root"], "--project", str(work), "--game-dir", str(mine),
                    "--rebuild", "--no-zip", "--look-secs", "1.5"] + list(extra))


def test_e2e_rebuild_lifts_and_builds_from_the_recipe_without_probing(sdk, monkeypatch,
                                                                     tmp_path, cargo):
    runs = [{"froze": True}, {"froze": True, "lock": ["RECOMP_GUEST_LOCK=1"]}, {}]
    code, st, proj = go(sdk, monkeypatch, runs, package=True, launcher=True)
    assert code == 0
    work, mine = player_copy(sdk, proj, tmp_path)
    before = json.loads(os.environ and open(os.environ["FAKE_PLAN"]).read())
    code = rebuild(sdk, work, mine)
    after = json.loads(open(os.environ["FAKE_PLAN"]).read())
    assert code == 0
    assert after["probe_calls"] == before["probe_calls"]           # no probe
    assert after["builds"] == before["builds"] + 1
    assert "--back-edge-yield" in after["lifts"][-1]               # the recipe's lock
    d = work / "dist" / "some-game"                                # the recipe's name
    assert (d / "game.exe").exists() and (d / "recomp.env").exists()
    assert not (d / ar.launcher_name("Some Game")).exists()        # the player has one
    assert cargo.read_text().count("\n") == 1
    s = summary(work)
    assert s["rebuild"] and s["name"] == "Some Game" and s["recipe_verdict"] == "running"
    assert s["verdict"] == "running" and s["reached"]
    assert after["look_env"][-1]["RECOMP_GAME_DIR"] == str(mine)
    assert not list(work.glob("*.bak*")) and not (work / ".git").exists()   # no export
    assert "export:" not in (work / "auto_recomp" / "auto_recomp.log").read_text()
    # a second rebuild still knows the recipe's verdict
    assert rebuild(sdk, work, mine) == 0
    assert summary(work)["recipe_verdict"] == "running"


def test_e2e_rebuild_falls_short_of_the_recipe(sdk, monkeypatch, tmp_path):
    code, st, proj = go(sdk, monkeypatch, [{}], package=True)
    work, mine = player_copy(sdk, proj, tmp_path)
    p = json.loads(open(os.environ["FAKE_PLAN"]).read())
    p["looks"] = [{"black": True}]
    open(os.environ["FAKE_PLAN"], "w").write(json.dumps(p))
    assert rebuild(sdk, work, mine) == 3
    assert summary(work)["verdict"] == "black"
    # the next rebuild is still held to the recipe's verdict, not the last one's
    assert rebuild(sdk, work, mine) == 3


def test_e2e_rebuild_looks_with_the_pad_that_worked(sdk, monkeypatch, tmp_path):
    code, st, proj = go(sdk, monkeypatch, [{}], package=True)
    work, mine = player_copy(sdk, proj, tmp_path)
    (work / "config").mkdir(exist_ok=True)
    (work / "config" / "test_pad.txt").write_text("45000:b\n")
    assert rebuild(sdk, work, mine) == 0
    env = json.loads(open(os.environ["FAKE_PLAN"]).read())["look_env"][-1]
    assert env["RECOMP_PAD_SCRIPT"] == "@" + str(work / "config" / "test_pad.txt")


def test_e2e_rebuild_tells_another_xbe(sdk, monkeypatch, tmp_path):
    code, st, proj = go(sdk, monkeypatch, [{}], package=True)
    work, mine = player_copy(sdk, proj, tmp_path)
    (mine / "default.xbe").write_bytes(b"XBEH other region")
    assert rebuild(sdk, work, mine) == 0
    assert "not the one the recipe was made from" in (
        work / "auto_recomp" / "auto_recomp.log").read_text()


def test_e2e_rebuild_needs_a_project(sdk, monkeypatch, tmp_path):
    monkeypatch.setenv("FAKE_PLAN", str(tmp_path / "none.json"))
    assert rebuild(sdk, tmp_path / "nothing", sdk["game"]) == 2


def test_parse_rebuild_refuses_all_and_no_package():
    for bad in (["--all"], ["--no-package"]):
        with pytest.raises(SystemExit):
            ar.parse(["--game-dir", "x", "--rebuild"] + bad)


def test_ensure_sdk_clones_and_checks_out_the_ref(sdk, tmp_path):
    head = git(sdk["root"], "rev-parse", "HEAD")
    (pathlib.Path(sdk["root"]) / "later.txt").write_text("x")
    git(sdk["root"], "add", "-A")
    git(sdk["root"], "commit", "-q", "-m", "later")
    dest = tmp_path / "clone" / "sdk"
    said = []
    assert ar.ensure_sdk(str(dest), sdk["root"], head, said.append)
    assert git(dest, "rev-parse", "HEAD") == head and not (dest / "later.txt").exists()
    # there already: no clone, a note when it is at another commit
    said.clear()
    git(dest, "checkout", "-q", "-")
    assert ar.ensure_sdk(str(dest), sdk["root"], head, said.append)
    assert git(dest, "rev-parse", "HEAD") != head and "recipe was made with" in said[0]


def test_ensure_sdk_will_not_clone_into_a_full_folder_or_without_a_url(tmp_path):
    full = tmp_path / "full"
    full.mkdir()
    (full / "mine.txt").write_text("x")
    said = []
    assert not ar.ensure_sdk(str(full), "https://example.invalid/x.git", None, said.append)
    assert "not empty" in said[0] and (full / "mine.txt").exists()
    assert not ar.ensure_sdk(str(tmp_path / "none"), None, None, said.append)


def test_e2e_main_clones_a_missing_sdk(sdk, monkeypatch, tmp_path):
    dest = tmp_path / "fresh-sdk"
    planf = sdk["tmp"] / "plan.json"
    planf.write_text(json.dumps({"runs": [{}]}))
    monkeypatch.setenv("FAKE_PLAN", str(planf))
    code = ar.main(["--sdk", str(dest), "--sdk-url", sdk["root"], "--game-dir", sdk["game"],
                    "--work", str(tmp_path / "w"), "--no-package", "--no-launcher"])
    assert code == 0 and (dest / "tools" / "first_boot.py").exists()


# ---------------------------------------------------------------- learn while you play

# The package's "game" for learn tests: walks a fixed world of files, one per
# step, and stops where the plan's rule says unless the rule's fix is on (from
# the shell or recomp.env beside it, as the runtime reads them). A session
# (RECOMP_PAD_RECORD) ends after its plan's files with the window closed; a
# replay (RECOMP_PAD_MOVIE) walks on until stopped.
FAKE_PLAYER = r'''
import json, os, sys, time
p = os.environ["FAKE_PLAN"]
st = json.load(open(p))
here = os.path.dirname(os.path.abspath(sys.argv[0]))
env = {}
envf = os.path.join(here, "recomp.env")
if os.path.exists(envf):
    print("[ENV] switches from %s" % envf)
    for ln in open(envf):
        ln = ln.strip()
        if ln and not ln.startswith("#") and "=" in ln:
            k, v = ln.split("=", 1)
            env[k] = v
env.update({k: v for k, v in os.environ.items() if k.startswith("RECOMP_")})
replay = "RECOMP_PAD_MOVIE" in env
session = "RECOMP_PAD_RECORD" in env
i = st.get("session_calls", 0)
if session:
    st["session_calls"] = i + 1
    open(env["RECOMP_PAD_RECORD"], "w").write("# xboxrecomp pad movie 1\n0 p1 -\n")
    plan = (st.get("sessions") or [{}])[min(i, len(st.get("sessions") or [{}]) - 1)]
else:
    plan = {}
st.setdefault("player_runs", []).append({"replay": replay, "session": session, "pid": os.getpid(),
                                         "env": {k: v for k, v in os.environ.items()
                                                 if k.startswith("RECOMP_")}})
json.dump(st, open(p, "w"))
if replay and "RECOMP_SAVE_DIR" in env:
    d = os.path.join(env["RECOMP_SAVE_DIR"], "UDATA", "4d530004")
    os.makedirs(d, exist_ok=True)
    open(os.path.join(d, "save.dat"), "w").write("written by a replay")
world = st.get("world", ["d:\\intro.xmv", "d:\\menu.bin", "d:\\level1.bin", "d:\\level2.bin",
                         "d:\\level3.bin", "d:\\level4.bin"])
rules = st.get("rules", [])
upto = plan.get("files", len(world))
if replay and st.get("replay_drift"):
    upto = 1
flips = 0
def gpu():
    print("[GPU] 60.00 fps (%d flips)" % flips)
    sys.stdout.flush()
for n, f in enumerate(world[:upto]):
    if f == st.get("icall_at") and session:
        print("[ICALL] Failed to resolve VA 0x00123450 (total calls: 1)")
    print("  [FILE] %s (disp 1 opts 0x60 from 0x00012345) -> 0x00000000" % f)
    for r in rules:
        broken = any(env.get(k) == v for k, v in r.get("breaks", {}).items())
        fixed = all(env.get(k) == v for k, v in r["fix"].items()) and not broken
        if r["at"] == f and not fixed:
            sys.stdout.flush()
            if r["kind"] == "crash":
                print("[CRASH] access violation at 0x00011111")
                sys.stdout.flush()
                sys.exit(3)
            if r["kind"] == "exited":
                print("[EXIT] HalReturnToFirmware 2")
                sys.stdout.flush()
                time.sleep(60)
            while True:              # froze: the same frame count from now on
                gpu()
                time.sleep(0.2)
    flips += 60
    gpu()
    time.sleep(0.15)
if session and not plan.get("stuck"):
    print("  [FBWIN] window closed: exiting")
    sys.exit(0)
while True:
    flips += 60
    gpu()
    time.sleep(0.15)
'''
# The switches it "reads" (learn skips one an exe has no getenv string for).
FAKE_PLAYER += "# reads: %s\n" % " ".join(sorted({p.split("=")[0] for v in ar.LEARN_TRIES.values()
                                                 for i in v for p in i.split("+")}))


def xbe_bytes(tid=0x4D530004):
    head = bytearray(0x200)
    head[:4] = b"XBEH"
    struct.pack_into("<I", head, 0x104, 0x10000)
    struct.pack_into("<I", head, 0x118, 0x10000 + 0x180)
    struct.pack_into("<I", head, 0x180 + 8, tid)
    return bytes(head)


@pytest.fixture
def pkg(tmp_path, monkeypatch):
    """A package of a game whose 'exe' is FAKE_PLAYER, a game folder with an
    XBE, and saves in a private XDG data dir. Replays get a 1 s margin."""
    if os.name == "nt":
        pytest.skip("the fake game is a POSIX script; the PC run covers Windows")
    d = tmp_path / "dist" / "some-game"
    (d / "rebuild" / "recipe" / "auto_recomp").mkdir(parents=True)
    (d / "rebuild" / "recipe" / "auto_recomp" / "summary.json").write_text(
        json.dumps({"name": "Some Game", "verdict": "running"}))
    (d / "rebuild" / "game.json").write_text(json.dumps({"exe": "game.exe"}))
    (d / "recomp.env").write_text("RECOMP_PB_EXEC=1\n")
    (d / "host.env").write_text("RECOMP_HID=auto\n")
    exe = d / "game.exe"
    exe.write_text("#!%s -u\n" % sys.executable + FAKE_PLAYER)
    exe.chmod(0o755)
    game = tmp_path / "My Game"
    game.mkdir()
    (game / "default.xbe").write_bytes(xbe_bytes())
    (d / "play.cfg").write_text(str(game) + "\n")
    data = tmp_path / "xdg"
    save = data / "xboxrecomp" / "UDATA" / "4d530004"
    save.mkdir(parents=True)
    (save / "save.dat").write_text("the player's own save")
    (data / "xboxrecomp" / "UDATA" / "other-game").mkdir()
    monkeypatch.setenv("XDG_DATA_HOME", str(data))
    monkeypatch.setattr(ar, "REPLAY_MARGIN", 1.5)
    planf = tmp_path / "plan.json"
    monkeypatch.setenv("FAKE_PLAN", str(planf))
    return {"dir": d, "game": game, "plan": planf, "save": save, "tmp": tmp_path}


def learn(pkg, *extra, **plan):
    """One --learn session on the fake package (plan written first when given)."""
    if plan:
        old = json.loads(pkg["plan"].read_text()) if pkg["plan"].exists() else {}
        old.update(plan)
        pkg["plan"].write_text(json.dumps(old))
    code = ar.main(["--learn", "--package", str(pkg["dir"]), "--sdk",
                    str(pkg["tmp"] / "no-sdk"), "--freeze-stop", "1", "--no-wait"]
                   + list(extra))
    return code, json.loads(pkg["plan"].read_text()), learned(pkg)


def learned(pkg):
    p = pkg["dir"] / "learn" / "learn.json"
    return json.loads(p.read_text()) if p.exists() else None


FREEZE_L2 = {"at": "d:\\level2.bin", "kind": "froze", "fix": {"RECOMP_PVIDEO": "1"}}


def test_learn_tries_are_switches_env_probe_tries_too():
    import ast        # read the lists, not import: other tests leave a fake "tools" loaded
    tree = ast.parse(open(os.path.join(REAL_SDK, "tools", "env_probe.py")).read())
    lists = {n.targets[0].id: ast.literal_eval(n.value) for n in tree.body
             if isinstance(n, ast.Assign) and isinstance(n.targets[0], ast.Name)
             and n.targets[0].id in ("CANDIDATES", "LATE", "INPUT")}
    known = {p for c in lists["CANDIDATES"] + lists["LATE"] + lists["INPUT"]
             for p in c.split("+")}
    for kind, items in ar.LEARN_TRIES.items():
        for item in items:
            for part in item.split("+"):
                assert part in known, (kind, part)


def test_xbe_title_id(tmp_path):
    x = tmp_path / "default.xbe"
    x.write_bytes(xbe_bytes(0x4541000D))
    assert ar.xbe_title_id(str(x)) == "4541000d"
    x.write_bytes(b"nope")
    assert ar.xbe_title_id(str(x)) is None


def test_save_roots_follow_the_runtime(tmp_path):
    game = tmp_path / "g"
    (game / "UDATA").mkdir(parents=True)
    r = ar.save_roots({"RECOMP_SAVE_DIR": "/s"}, str(game), "/cwd")
    assert r == {"UDATA": "/s", "TDATA": "/s"}
    if os.name == "nt":
        return
    r = ar.save_roots({"XDG_DATA_HOME": str(tmp_path / "x")}, str(game), "/cwd")
    assert r["UDATA"] == str(game)                       # left in the game dir
    assert r["TDATA"] == str(tmp_path / "x" / "xboxrecomp")
    (tmp_path / "x" / "xboxrecomp" / "UDATA").mkdir(parents=True)
    r = ar.save_roots({"XDG_DATA_HOME": str(tmp_path / "x")}, str(game), "/cwd")
    assert r["UDATA"] == str(tmp_path / "x" / "xboxrecomp")
    assert ar.save_roots({"HOME": "/h"}, str(tmp_path / "none"), "/c")["UDATA"] == \
        os.path.join("/h", ".local", "share", "xboxrecomp")


def test_snapshot_saves_copies_only_this_title(tmp_path):
    root = tmp_path / "r"
    for d in ("UDATA/4d530004", "UDATA/OTHER", "TDATA/4D530004"):
        (root / d).mkdir(parents=True)
        (root / d / "f").write_text(d)
    n = ar.snapshot_saves({"UDATA": str(root), "TDATA": str(root)}, "4d530004",
                          str(tmp_path / "snap"))
    assert n == 2
    assert pkg_files(tmp_path / "snap") == ["TDATA/4D530004/f", "UDATA/4d530004/f"]


def test_set_switches_replaces_a_value_and_keeps_the_rest(tmp_path):
    f = tmp_path / "recomp.env"
    f.write_text("# note\nRECOMP_VBLANK=1\nRECOMP_PB_EXEC=1\n")
    ar.set_switches(str(f), ["RECOMP_VBLANK=paced", "RECOMP_PB_EXEC=1+RECOMP_PVIDEO=1"], "why")
    on = ar.env_switches(str(f))
    assert on == {"RECOMP_VBLANK": "paced", "RECOMP_PB_EXEC": "1", "RECOMP_PVIDEO": "1"}
    t = f.read_text()
    assert "# RECOMP_VBLANK=1" in t and "# auto_recomp learn: why" in t and "# note" in t


def test_together_takes_one_value_per_switch():
    assert ar.together(["RECOMP_CS_MODE=single", "RECOMP_A=1", "RECOMP_CS_MODE=guest",
                        "RECOMP_A=1+RECOMP_B=1", "RECOMP_C=1"]) == \
        ["RECOMP_CS_MODE=single", "RECOMP_A=1", "RECOMP_C=1"]


def test_learn_tries_skip_what_is_on_tried_or_unread(tmp_path):
    exe = tmp_path / "g.exe"
    exe.write_bytes(b"RECOMP_PVIDEO RECOMP_VBLANK RECOMP_GUEST_LOCK RECOMP_GUEST_CPUS")
    got = ar.learn_tries("froze", {"RECOMP_VBLANK": "paced"}, str(exe),
                         {"RECOMP_PVIDEO=1": "fails"})
    assert got == ["RECOMP_GUEST_LOCK=1+RECOMP_GUEST_CPUS=one"]


def test_spot_and_session_end():
    files = [["d:\\a", 1.0], ["d:\\b", 5.0], ["d:\\c", 30.0]]
    assert ar.spot_of("froze", 6.0, files) == ("froze after d:\\b", "d:\\b")
    assert ar.spot_of("crash", 0.0, [])[0] == "crash after boot"
    r = {"stopped": None, "secs": 10.0, "code": 0, "froze_at": None}
    assert ar.session_end("  [FBWIN] window closed: exiting\n", r) == ("quit", 10.0)
    assert ar.session_end("  [FBWIN] window closed: exiting\n", dict(r, code=3))[0] == "quit"
    assert ar.session_end("[CRASH] x\n", dict(r, code=3))[0] == "crash"
    assert ar.session_end("[EXIT] HalReturnToFirmware 2\n", r)[0] == "exited"
    assert ar.session_end("", dict(r, stopped="stuck", froze_at=4.0)) == ("froze", 4.0)
    # closed by the player 30 s after the last new frame: it had frozen
    shut = dict(r, secs=100.0, quiet=30.0, last_frame=70.0)
    assert ar.session_end("  [FBWIN] window closed: exiting\n", shut) == ("froze", 70.0)
    assert ar.session_end("", dict(shut, quiet=5.0))[0] == "quit"


def test_e2e_learn_replays_a_freeze_and_locks_the_switch_that_gets_past(pkg):
    code, st, lr = learn(pkg, rules=[FREEZE_L2])
    assert code == 0
    s = lr["sessions"][0]
    assert (s["end"], s["spot"]) == ("froze", "froze after d:\\level2.bin")
    assert s["movie"] and s["saves"] == 1
    f = lr["failures"]["froze after d:\\level2.bin"]
    assert f["repro"] == {"1": True} and f["fixed_by"] == ["RECOMP_PVIDEO=1"]
    assert f["runs"]["1"]["(as is)"] == "same"
    assert ar.env_switches(str(pkg["dir"] / "recomp.env"))["RECOMP_PVIDEO"] == "1"
    assert lr["trial"] is None
    # replays play the movie from a copy of the saves taken before the session
    replays = [r for r in st["player_runs"] if r["replay"]]
    assert replays and all(r["env"]["RECOMP_PAD_MOVIE"].endswith("movie.txt") for r in replays)
    assert all(r["env"]["RECOMP_SAVE_DIR"] != str(pkg["save"].parent.parent)
               and r["env"]["RECOMP_MUTE"] == "1" for r in replays)
    assert (pkg["save"] / "save.dat").read_text() == "the player's own save"
    snap = pkg["dir"] / "learn" / "sessions" / "001" / "save_start" / "UDATA"
    assert os.listdir(snap) == ["4d530004"]
    # the player's session had host.env and the recording on, no movie
    sess = [r for r in st["player_runs"] if r["session"]][0]["env"]
    assert sess["RECOMP_HID"] == "auto" and "RECOMP_PAD_MOVIE" not in sess
    rep = (pkg["dir"] / "learn" / "report.md").read_text()
    assert "fixed by RECOMP_PVIDEO=1" in rep
    # next session gets past it with the locked switch
    code, st, lr = learn(pkg)
    s2 = lr["sessions"][1]
    assert s2["end"] == "quit" and s2["new_files"] == 2         # level3, level4
    assert len(lr["files"]) == 6


def test_e2e_learn_drops_switches_it_passes_without(pkg):
    code, st, lr = learn(pkg, rules=[FREEZE_L2])
    runs = lr["failures"]["froze after d:\\level2.bin"]["runs"]["1"]
    assert any(k.count(",") >= 2 and v == "pass" for k, v in runs.items())   # all at once
    assert lr["locked"][0]["switches"] == ["RECOMP_PVIDEO=1"]


def test_e2e_learn_finds_two_switches_that_only_work_together(pkg):
    rule = {"at": "d:\\level2.bin", "kind": "froze",
            "fix": {"RECOMP_PVIDEO": "1", "RECOMP_TITLE_KEVENTS": "1"}}
    code, st, lr = learn(pkg, rules=[rule])
    assert sorted(lr["locked"][0]["switches"]) == ["RECOMP_PVIDEO=1", "RECOMP_TITLE_KEVENTS=1"]
    on = ar.env_switches(str(pkg["dir"] / "recomp.env"))
    assert on["RECOMP_PVIDEO"] == "1" and on["RECOMP_TITLE_KEVENTS"] == "1"
    assert "RECOMP_D3D_CAUGHT_UP_FILL" not in on


def test_e2e_learn_crash_one_at_a_time_when_all_at_once_breaks(pkg):
    rule = {"at": "d:\\level1.bin", "kind": "crash", "fix": {"RECOMP_EXT_VMA": "1"},
            "breaks": {"RECOMP_CS_MODE": "single"}}
    code, st, lr = learn(pkg, rules=[rule])
    f = lr["failures"]["crash after d:\\level1.bin"]
    assert f["fixed_by"] == ["RECOMP_EXT_VMA=1"]
    assert f["tried"]["RECOMP_HEAP_RECLAIM=1"] == "fails"
    assert "RECOMP_CS_MODE" not in ar.env_switches(str(pkg["dir"] / "recomp.env"))


def test_e2e_learn_replay_that_drifts_hands_over_to_a_live_trial(pkg):
    code, st, lr = learn(pkg, rules=[FREEZE_L2], replay_drift=True)
    f = lr["failures"]["froze after d:\\level2.bin"]
    assert f["repro"] == {"1": False} and lr["trial"]["item"] == "RECOMP_D3D_CAUGHT_UP_FILL=1"
    assert "RECOMP_D3D_CAUGHT_UP_FILL" not in ar.env_switches(str(pkg["dir"] / "recomp.env"))
    # the trial does not help: it froze there again; the next one is lined up
    code, st, lr = learn(pkg)
    sess = [r for r in st["player_runs"] if r["session"]][-1]["env"]
    assert sess["RECOMP_D3D_CAUGHT_UP_FILL"] == "1"
    f = lr["failures"]["froze after d:\\level2.bin"]
    assert f["tried"]["RECOMP_D3D_CAUGHT_UP_FILL=1"] == "fails"
    assert lr["trial"]["item"] == "RECOMP_PVIDEO=1"
    # this one gets past: locked
    code, st, lr = learn(pkg)
    assert lr["trial"] is None
    assert lr["failures"]["froze after d:\\level2.bin"]["fixed_by"] == ["RECOMP_PVIDEO=1"]
    assert ar.env_switches(str(pkg["dir"] / "recomp.env"))["RECOMP_PVIDEO"] == "1"
    assert "RECOMP_D3D_CAUGHT_UP_FILL" not in ar.env_switches(str(pkg["dir"] / "recomp.env"))


def test_e2e_learn_too_far_in_to_replay_and_a_trial_never_reached(pkg):
    code, st, lr = learn(pkg, "--replay-max", "0", rules=[FREEZE_L2])
    assert not [r for r in st["player_runs"] if r["replay"]]
    assert lr["trial"]["item"] == "RECOMP_D3D_CAUGHT_UP_FILL=1"
    for n in range(ar.TRIAL_SESSIONS):
        code, st, lr = learn(pkg, sessions=[{}, {"files": 1}])    # quits before level2
    assert lr["trial"] is None
    assert lr["failures"]["froze after d:\\level2.bin"]["tried"] == {}


def test_e2e_learn_stuck_button_counts_as_a_freeze(pkg):
    (pkg["dir"] / "learn").mkdir()
    (pkg["dir"] / "learn" / "stuck").write_text("")
    code, st, lr = learn(pkg, "--no-replay", sessions=[{"stuck": True}])
    assert lr["sessions"][0]["end"] == "froze"
    assert not (pkg["dir"] / "learn" / "stuck").exists()


def test_e2e_learn_done_exports_to_the_repo(pkg, tmp_path):
    learn(pkg, rules=[FREEZE_L2])
    repo = tmp_path / "game-repo"
    make_repo(repo, {"README.md": "x\n"})
    code, st, lr = learn(pkg, "--learn-done", "--repo", str(repo))
    assert code == 0 and lr["finished"]
    b = git(repo, "branch", "--list", "auto-recomp/*").split()[0]
    assert "RECOMP_PVIDEO=1" in git(repo, "show", b + ":recomp.env")
    assert "Learn while you play" in git(repo, "show", b + ":auto_recomp/learn_report.md")


def test_e2e_learn_seeds_rebuild_and_install_the_new_exe(sdk, monkeypatch, tmp_path):
    code, st, proj = go(sdk, monkeypatch, [{}], package=True)
    d = proj / "dist" / "some-game"
    player = tmp_path / "player.py"
    player.write_text("#!%s -u\n" % sys.executable + FAKE_PLAYER)
    player.chmod(0o755)
    shutil.copy2(player, d / "game.exe")
    monkeypatch.setenv("FAKE_GAME_SRC", str(player))          # what a rebuild makes
    monkeypatch.setenv("XDG_DATA_HOME", str(tmp_path / "xdg"))
    p = json.loads(open(os.environ["FAKE_PLAN"]).read())
    p.update(icall_at="d:\\level1.bin", seed_adds=1, rules=[])
    open(os.environ["FAKE_PLAN"], "w").write(json.dumps(p))
    builds = p["builds"]
    code = ar.main(["--learn", "--package", str(d), "--sdk", sdk["root"], "--project",
                    str(proj), "--game-dir", sdk["game"], "--freeze-stop", "1", "--no-wait"])
    assert code == 0
    lr = json.loads((d / "learn" / "learn.json").read_text())
    p = json.loads(open(os.environ["FAKE_PLAN"]).read())
    assert lr["seeds"] == 1 and lr["sessions"][0]["seeds"] == 1
    assert p["builds"] == builds + 1
    assert (d / "game.exe.bak").exists()
    assert json.loads((proj / "config" / "seed_functions.json").read_text())


def test_e2e_learn_locking_the_guest_lock_rebuilds(sdk, monkeypatch, tmp_path):
    code, st, proj = go(sdk, monkeypatch, [{}], package=True)
    d = proj / "dist" / "some-game"
    player = tmp_path / "player.py"
    player.write_text("#!%s -u\n" % sys.executable + FAKE_PLAYER)
    player.chmod(0o755)
    shutil.copy2(player, d / "game.exe")
    monkeypatch.setenv("FAKE_GAME_SRC", str(player))
    monkeypatch.setenv("XDG_DATA_HOME", str(tmp_path / "xdg"))
    monkeypatch.setattr(ar, "REPLAY_MARGIN", 1.5)
    rule = {"at": "d:\\level2.bin", "kind": "froze",
            "fix": {"RECOMP_GUEST_LOCK": "1", "RECOMP_GUEST_CPUS": "one"}}
    p = json.loads(open(os.environ["FAKE_PLAN"]).read())
    p.update(rules=[rule])
    open(os.environ["FAKE_PLAN"], "w").write(json.dumps(p))
    code = ar.main(["--learn", "--package", str(d), "--sdk", sdk["root"], "--project",
                    str(proj), "--game-dir", sdk["game"], "--freeze-stop", "1", "--no-wait"])
    assert code == 0
    p = json.loads(open(os.environ["FAKE_PLAN"]).read())
    assert ar.env_switches(str(proj / "recomp.env"))["RECOMP_GUEST_LOCK"] == "1"
    assert "--back-edge-yield" in p["lifts"][-1]


def test_parse_learn_finds_the_package_beside_its_rebuild_copy(tmp_path, monkeypatch):
    monkeypatch.setattr(ar, "HERE", str(tmp_path / "pkg" / "rebuild"))
    (tmp_path / "pkg" / "rebuild").mkdir(parents=True)
    (tmp_path / "pkg" / "recomp.env").write_text("")
    assert ar.parse(["--learn"]).package == str(tmp_path / "pkg")
    monkeypatch.setattr(ar, "HERE", str(tmp_path))
    with pytest.raises(SystemExit):
        ar.parse(["--learn"])


def test_learn_sigterm_ends_the_game_too(pkg):
    """The launcher's Stop on Linux: SIGTERM to auto_recomp, which ends the
    game it started (in its own process group) on the way out."""
    pkg["plan"].write_text(json.dumps({"sessions": [{"stuck": True}]}))
    p = subprocess.Popen([sys.executable, ar.__file__, "--learn", "--package", str(pkg["dir"]),
                          "--sdk", str(pkg["tmp"] / "no-sdk"), "--freeze-stop", "0",
                          "--no-wait"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    pid = None
    for _ in range(100):
        time.sleep(0.1)
        try:
            runs = json.loads(pkg["plan"].read_text()).get("player_runs")
        except ValueError:
            continue
        if runs:
            pid = runs[0]["pid"]
            break
    assert pid
    time.sleep(0.5)
    p.terminate()
    assert p.wait(30) == 130
    time.sleep(0.5)
    with pytest.raises(OSError):
        os.kill(pid, 0)
    assert not (pkg["dir"] / ar.LOCK).exists()
