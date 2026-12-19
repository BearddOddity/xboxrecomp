"""tests for tools/first_boot.py: the parts that decide whether to go round again."""

from __future__ import annotations

from tools import first_boot


def test_seed_input_keeps_only_what_seed_from_log_reads(tmp_path):
    (tmp_path / "a.log").write_text(
        "  [FILE] d:\\x.bin -> 0x00000000\n"
        "[ICALL] Failed to resolve VA 0x00123450 (total calls: 1746)\n", encoding="utf-8")
    (tmp_path / "b.log").write_text(
        "  [KERNEL] PsCreateSystemThreadEx #2: routine=0x00012340 ctx1=0x00123450 ctx2=0\n"
        "[GPU] 60.00 fps (900 flips)\n", encoding="utf-8")
    (tmp_path / "notes.txt").write_text("Failed to resolve VA 0x1\n", encoding="utf-8")
    assert first_boot.seed_input(str(tmp_path)) == [
        "[ICALL] Failed to resolve VA 0x00123450 (total calls: 1746)",
        "  [KERNEL] PsCreateSystemThreadEx #2: routine=0x00012340 ctx1=0x00123450 ctx2=0"]
    assert first_boot.seed_input(str(tmp_path / "missing")) == []


def test_new_seeds_reads_the_count_seed_from_log_added():
    assert first_boot.new_seeds("  + 0020FC4D  alias\nseeds: 4 (+4) -> x.json\n") == 4
    assert first_boot.new_seeds("seeds: 4 (+0) -> x.json\n") == 0
    assert first_boot.new_seeds("no seeds found\n") == 0


def _probe_call(tmp_path, monkeypatch, *more):
    """The env_probe command main() runs for one round, with every step faked."""
    proj = tmp_path / "game"
    (proj / "build" / "Release").mkdir(parents=True)
    (proj / "build" / "Release" / "game.exe").write_text("")
    calls = []

    def fake_run(cmd, log, cwd=None, env=None):
        calls.append(cmd)
        open(log, "a").close()
        return True

    monkeypatch.setattr(first_boot, "_run", fake_run)
    assert first_boot.main([str(proj), "--game-dir", str(tmp_path), "--rounds", "1", *more]) == 0
    probe = [c for c in calls if "tools.env_probe" in c]
    assert len(probe) == 1
    return probe[0]


def test_final_secs_is_passed_to_env_probe_only_when_given(tmp_path, monkeypatch):
    cmd = _probe_call(tmp_path, monkeypatch)
    assert "--final-secs" not in cmd   # env_probe's own default stays the default
    assert cmd[cmd.index("--secs") + 1] == "30"
    cmd = _probe_call(tmp_path / "slow", monkeypatch, "--final-secs", "300")
    assert cmd[cmd.index("--final-secs") + 1] == "300.0"


def test_probe_cmd():
    assert first_boot.probe_cmd("g.exe", 30, "recomp.env", "logs", "x.xbe") == [
        "tools.env_probe", "g.exe", "--secs", "30", "--lock",
        "--env", "recomp.env", "--logs", "logs", "--xbe", "x.xbe"]
    assert first_boot.probe_cmd("g.exe", 30, "e", "l", "x", 300)[-2:] == ["--final-secs", "300"]
