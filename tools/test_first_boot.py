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


def test_built_program_on_each_system(tmp_path):
    build = tmp_path / "build"
    (build / "Release").mkdir(parents=True)
    assert first_boot.built_program(str(build)) is None
    # make and Ninja: no ending, in build/ itself, named after the project
    (build / "CMakeCache.txt").write_text("//Value Computed by CMake\n"
                                          "CMAKE_PROJECT_NAME:STATIC=my_game_recomp\n")
    assert first_boot.built_program(str(build)) is None
    (build / "Makefile").write_text("")
    (build / "my_game_recomp").write_text("")
    assert first_boot.built_program(str(build)) == str(build / "my_game_recomp")
    # Visual Studio: an .exe in the configuration's folder
    (build / "Release" / "my_game_recomp.exe").write_text("")
    assert first_boot.built_program(str(build)) == str(build / "Release" / "my_game_recomp.exe")


def test_default_xbe_in_any_case(tmp_path):
    assert first_boot.default_xbe(str(tmp_path)) == str(tmp_path / "default.xbe")
    assert first_boot.default_xbe(str(tmp_path / "missing")) == str(tmp_path / "missing" / "default.xbe")
    (tmp_path / "Default.xbe").write_text("")
    assert first_boot.default_xbe(str(tmp_path)) == str(tmp_path / "Default.xbe")


def test_new_seeds_reads_the_count_seed_from_log_added():
    assert first_boot.new_seeds("  + 0020FC4D  alias\nseeds: 4 (+4) -> x.json\n") == 4
    assert first_boot.new_seeds("seeds: 4 (+0) -> x.json\n") == 0
    assert first_boot.new_seeds("no seeds found\n") == 0


def _first_boot(tmp_path, monkeypatch, probe_results=(), *more):
    """main() for one round with every step faked: each step exits 0 at once,
    and the env_probe runs take (exit code, seconds) from probe_results in
    turn (then (0, 60)). Returns (main's result, the commands run)."""
    proj = tmp_path / "game"
    (proj / "build" / "Release").mkdir(parents=True)
    (proj / "build" / "Release" / "game.exe").write_text("")
    calls, results = [], list(probe_results)

    def fake_call(cmd, log, cwd=None, env=None):
        calls.append(cmd)
        open(log, "a").close()
        if "tools.env_probe" in cmd:
            return results.pop(0) if results else (0, 60.0)
        return 0, 1.0

    monkeypatch.setattr(first_boot, "_call", fake_call)
    monkeypatch.setattr(first_boot, "NO_START_SECS", 0.01)
    code = first_boot.main([str(proj), "--game-dir", str(tmp_path), "--rounds", "1", *more])
    return code, calls


def _probe_call(tmp_path, monkeypatch, *more):
    """The env_probe command main() runs for one round."""
    code, calls = _first_boot(tmp_path, monkeypatch, (), *more)
    assert code == 0
    probe = [c for c in calls if "tools.env_probe" in c]
    assert len(probe) == 1
    return probe[0]


def test_exit_text_shows_windows_status_codes_in_hex():
    assert first_boot.exit_text(3221225794) == "0xC0000142"     # DLL init failed
    assert first_boot.exit_text(-1073741502) == "0xC0000142"
    assert first_boot.exit_text(1) == "1" and first_boot.exit_text(0) == "0"


def test_a_probe_that_fails_stops_first_boot(tmp_path, monkeypatch, capsys):
    # dies at once twice (seen: 0xC0000142 after 0 s, right after a session
    # restart): tried once more, then an error, never "done"
    code, calls = _first_boot(tmp_path, monkeypatch, [(3221225794, 0.0), (3221225794, 0.0)])
    out = capsys.readouterr().out
    assert code == 1
    assert len([c for c in calls if "tools.env_probe" in c]) == 2
    assert "env_probe exited 0xC0000142 after 0s without running the game" in out
    assert "env_probe failed (exit 0xC0000142)" in out and "done" not in out
    # fails after running a while: no second try
    code, calls = _first_boot(tmp_path / "b", monkeypatch, [(1, 600.0)])
    assert code == 1 and len([c for c in calls if "tools.env_probe" in c]) == 1


def test_a_probe_that_did_not_start_is_tried_once_more(tmp_path, monkeypatch, capsys):
    code, calls = _first_boot(tmp_path, monkeypatch, [(3221225794, 0.0), (0, 900.0)])
    out = capsys.readouterr().out
    assert code == 0 and len([c for c in calls if "tools.env_probe" in c]) == 2
    assert "no unresolved call targets: done" in out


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


def test_probe_summary_shows_what_the_late_and_speed_passes_added():
    out = ["plain run: alive 30\n", "  + RECOMP_PB_EXEC=1  KEEP\n",
           "No new switch got the game further in 30s runs.\n",
           "final run, 150s: alive 150 FROZE\n",
           "all 5 together   no help\n",
           "Helped past the stall: RECOMP_D3D_CAUGHT_UP_FILL=1\n",
           "Kept: RECOMP_D3D_CAUGHT_UP_FILL=1\n",
           "RECOMP_GPU_BACKEND=d3d11   fps 600.0   runs ahead of the vblank\n",
           "Faster: RECOMP_GPU_BACKEND=d3d11, RECOMP_FLIP_PACING=1\n",
           "Kept: RECOMP_D3D_CAUGHT_UP_FILL=1, RECOMP_GPU_BACKEND=d3d11, RECOMP_FLIP_PACING=1\n",
           "Locked into recomp.env.\n"]
    assert first_boot.probe_summary(out) == [
        "plain run: alive 30", "No new switch got the game further in 30s runs.",
        "final run, 150s: alive 150 FROZE",
        "Helped past the stall: RECOMP_D3D_CAUGHT_UP_FILL=1",
        "Kept: RECOMP_D3D_CAUGHT_UP_FILL=1",
        "Faster: RECOMP_GPU_BACKEND=d3d11, RECOMP_FLIP_PACING=1",
        "Kept: RECOMP_D3D_CAUGHT_UP_FILL=1, RECOMP_GPU_BACKEND=d3d11, RECOMP_FLIP_PACING=1"]


def test_lift_args_adds_back_edge_yield_only_with_the_guest_lock_on(tmp_path):
    env = tmp_path / "recomp.env"
    assert first_boot.lift_args(str(env)) == []                 # no file
    env.write_text("RECOMP_PB_EXEC=1\n", encoding="utf-8")
    assert first_boot.lift_args(str(env)) == []
    env.write_text("# RECOMP_GUEST_LOCK=1\nRECOMP_PB_EXEC=1\n", encoding="utf-8")
    assert first_boot.lift_args(str(env)) == []                 # commented out
    env.write_text("RECOMP_GUEST_LOCK=0\n", encoding="utf-8")
    assert first_boot.lift_args(str(env)) == []
    env.write_text("RECOMP_GUEST_LOCKS=1\n", encoding="utf-8")
    assert first_boot.lift_args(str(env)) == []                 # another key
    env.write_text("# one\n  RECOMP_GUEST_LOCK = 1  \n", encoding="utf-8")
    assert first_boot.lift_args(str(env)) == ["--back-edge-yield"]


def _recomp_call(tmp_path, monkeypatch, env_text):
    proj = tmp_path / "game"
    proj.mkdir()
    if env_text is not None:
        (proj / "recomp.env").write_text(env_text, encoding="utf-8")
    code, calls = _first_boot(tmp_path, monkeypatch)
    assert code == 0
    recomp = [c for c in calls if "tools.recomp" in c]
    assert len(recomp) == 1
    return recomp[0]


def test_the_lift_yields_at_back_edges_when_recomp_env_turns_the_lock_on(tmp_path, monkeypatch):
    assert "--back-edge-yield" in _recomp_call(
        tmp_path, monkeypatch, "RECOMP_GUEST_LOCK=1\nRECOMP_GUEST_CPUS=one\n")


def test_the_lift_is_unchanged_without_the_lock(tmp_path, monkeypatch):
    assert "--back-edge-yield" not in _recomp_call(tmp_path, monkeypatch, "RECOMP_PB_EXEC=1\n")
