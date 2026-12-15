"""tests for tools/env_probe.py, driving a fake game instead of a real exe."""

from __future__ import annotations

import sys

from tools import env_probe

FAKE_GAME = r'''
import os, sys
e = os.environ.get
files = 3 + (5 if e("RECOMP_PB_EXEC") else 0)
for i in range(files):
    print("  [FILE] D:\\g\\f%d.bin (disp 1 opts 0x0 from 0x00011000) -> 0x00000000" % i)
print("  [FILE] D:\\g\\gone.bin (disp 1) -> 0xC0000034 FAILED (win32 err=2)")
for i in range(1, 3):
    print("  [KERNEL] PsCreateSystemThreadEx #%d: routine=0x00012345 ctx1=0 ctx2=0" % i)
if e("RECOMP_PB_EXEC") and e("RECOMP_VBLANK"):
    print("[GPU] 30.00 fps (120 flips)")
if e("RECOMP_GUEST_LOCK"):
    for i in range(20):
        print("  [FILE] D:\\g\\x%d.bin (disp 1 opts 0x0 from 0x00011000) -> 0x00000000" % i)
    print("[CRASH] Access violation at RIP=0x1, fault addr=0x0 (read)")
    sys.exit(1)
'''


def test_measure_reads_every_signal():
    m = env_probe.measure(
        "  [FILE] a (disp 1 opts 0x0 from 0x1) -> 0x00000000\n"
        "  [FILE] a (disp 1 opts 0x0 from 0x1) -> 0x00000000\n"
        "  [FILE] b (disp 1) -> 0xC0000034 FAILED\n"
        "  [KERNEL] PsCreateSystemThreadEx #4: routine=0x1\n"
        "[GPU] 1.00 fps (7 flips)\n[GPU] 2.00 fps (9 flips)\n", 12.7, False)
    assert m == {"alive": 12, "flips": 9, "files": 1, "threads": 4, "crashed": False}


def test_further_respects_order_noise_and_crashes():
    base = {"alive": 30, "flips": 0, "files": 10, "threads": 2, "crashed": False}
    assert env_probe.further(dict(base, files=12), base, {})
    assert not env_probe.further(dict(base, files=12), base, {"files": 3})
    assert not env_probe.further(dict(base, alive=10, files=99), base, {})
    assert not env_probe.further(dict(base, files=99, crashed=True), base, {})
    crashed = dict(base, alive=3, crashed=True)
    assert env_probe.further(dict(crashed, alive=8), crashed, {})


def test_cycle_keeps_what_helps_and_locks_it(tmp_path, monkeypatch):
    game = tmp_path / "fake_game.py"
    game.write_text(FAKE_GAME)
    env = tmp_path / "recomp.env"
    env.write_text("# switches\nRECOMP_FB_WINDOW=1\n#RECOMP_PB_EXEC=1\n#RECOMP_VBLANK=1\n")
    monkeypatch.chdir(tmp_path)
    for k in ("RECOMP_PB_EXEC", "RECOMP_VBLANK", "RECOMP_GUEST_LOCK", "RECOMP_MUTE"):
        monkeypatch.delenv(k, raising=False)
    code = env_probe.main([
        "--secs", "20", "--env", str(env), "--logs", str(tmp_path / "logs"),
        "--only", "RECOMP_GUEST_LOCK=1,RECOMP_PB_EXEC=1,RECOMP_MUTE=1,RECOMP_VBLANK=1,RECOMP_FB_WINDOW=0",
        "--lock", sys.executable, str(game)])
    assert code == 0
    text = env.read_text()
    assert "\nRECOMP_PB_EXEC=1\n" in text            # files +5
    assert "\nRECOMP_VBLANK=1\n" in text             # flips, on top of PB_EXEC
    assert "RECOMP_GUEST_LOCK" not in text           # more files, but crashed
    assert "RECOMP_MUTE" not in text                 # no gain
    assert text.count("RECOMP_FB_WINDOW") == 1       # already on: not retried
    assert text.count("# env_probe") == 2
    assert len(list((tmp_path / "logs").glob("*.log"))) == 6
