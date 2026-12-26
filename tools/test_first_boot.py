"""tests for tools/first_boot.py: the parts that decide whether to go round again."""

from __future__ import annotations

import os
import shutil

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


def test_built_program_of_a_project_that_got_another_name(tmp_path):
    build = tmp_path / "My Game [USA]" / "build"
    (build / "Release").mkdir(parents=True)
    (build / "CMakeCache.txt").write_text("CMAKE_PROJECT_NAME:STATIC=new_recomp\n")
    for age, name in ((0, "new_recomp.exe"), (-60, "your_game_recomp.exe")):
        (build / "Release" / name).write_text("")
        now = (build / "Release" / name).stat().st_mtime
        os.utime(build / "Release" / name, (now - age, now - age))
    # the old one is newer on disk, and still the old one
    assert first_boot.built_program(str(build)) == str(build / "Release" / "new_recomp.exe")
    (build / "Release" / "new_recomp.exe").unlink()
    assert first_boot.built_program(str(build)) == str(build / "Release" / "your_game_recomp.exe")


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


def test_functions_written_by_hand_are_not_generated_too(tmp_path, monkeypatch):
    proj = tmp_path / "game"
    (proj / "src").mkdir(parents=True)
    (proj / "src" / "recomp_manual.c").write_text("")
    _, calls = _first_boot(tmp_path, monkeypatch)
    recomp = next(c for c in calls if "tools.recomp" in c)
    assert recomp[recomp.index("--exclude-manual") + 1] == str(proj / "src" / "recomp_manual.c")
    (proj / "src" / "recomp_manual.c").unlink()         # a project without that file
    shutil.rmtree(proj / "build")
    _, calls = _first_boot(tmp_path, monkeypatch)
    assert "--exclude-manual" not in next(c for c in calls if "tools.recomp" in c)


def test_only_what_the_lifter_does_not_own_is_cleared(tmp_path, monkeypatch):
    """Clearing a chunk the lifter leaves as it is would compile it again."""
    gen = tmp_path / "My [USA]" / "game" / "src" / "recomp" / "gen"
    gen.mkdir(parents=True)
    kept = ["recomp_0000.c", "recomp_dispatch.c", "recomp_funcs.h", "recomp_stubs_unresolved.c"]
    for name in kept + ["recomp_manual_old.c", "recomp_0000_backup.c"]:
        (gen / name).write_text("")
    assert _first_boot(tmp_path / "My [USA]", monkeypatch)[0] == 0
    assert sorted(p.name for p in gen.iterdir()) == kept


def test_the_rounds_of_the_last_run_go(tmp_path, monkeypatch):
    """The last picture is looked for in the round with the highest number."""
    old = tmp_path / "game" / "first_boot" / "round3" / "logs"
    old.mkdir(parents=True)
    (old / "best_frame.bmp").write_text("")
    assert _first_boot(tmp_path, monkeypatch)[0] == 0
    assert sorted(p.name for p in (tmp_path / "game" / "first_boot").glob("round*")) == ["round1"]


def test_the_game_gets_a_whole_path(tmp_path, monkeypatch):
    """The probe runs in the project's folder: a path from here means nothing there."""
    seen = {}
    monkeypatch.chdir(tmp_path)
    (tmp_path / "discs").mkdir()
    monkeypatch.setenv("PYTHONPATH", "mine")

    def call(cmd, log, cwd=None, env=None):
        open(log, "a").close()
        seen[cmd[2] if cmd[1:2] == ["-m"] else cmd[0]] = env
        return 0, 60.0
    monkeypatch.setattr(first_boot, "_call", call)
    build = tmp_path / "game" / "build"
    build.mkdir(parents=True)
    (build / "game.exe").write_text("")
    assert first_boot.main(["game", "--game-dir", "discs"]) == 0
    assert seen["tools.env_probe"]["RECOMP_GAME_DIR"] == str(tmp_path / "discs")
    assert seen["tools.recomp"]["PYTHONPATH"].endswith(os.pathsep + "mine")
    # what the tools print goes to a UTF-8 log, whatever this PC writes by itself
    assert seen["tools.xbe_parser"]["PYTHONIOENCODING"].startswith("utf-8")


def test_a_failed_seed_step_is_not_a_finished_boot(tmp_path, monkeypatch, capsys):
    monkeypatch.setattr(first_boot, "seed_input", lambda logs: ["Failed to resolve VA 0x00012340"])
    code, _ = _first_boot(tmp_path, monkeypatch)        # there is no XBE for it to read
    assert code == 1 and "seed_from_log failed" in capsys.readouterr().out


def test_the_sdk_the_project_finds_itself_is_not_nailed_down(tmp_path):
    """A path given to cmake with -D stays in build/, also after a fork came in."""
    proj, beside, inside = tmp_path / "game", tmp_path / "xboxrecomp", tmp_path / "game" / "xboxrecomp"
    elsewhere = tmp_path / "sdks" / "xboxrecomp"
    for folder in (beside, elsewhere, proj):
        folder.mkdir(parents=True)
        (folder / "CMakeLists.txt").write_text("")
    given = lambda sdk: "-DXBOXRECOMP_DIR=" + str(sdk).replace("\\", "/")
    assert first_boot.sdk_option(str(proj), str(beside)) == "-UXBOXRECOMP_DIR"
    assert first_boot.sdk_option(str(proj), str(elsewhere)) == given(elsewhere)
    inside.mkdir()                              # a submodule that is not filled in yet
    assert first_boot.sdk_option(str(proj), str(beside)) == "-UXBOXRECOMP_DIR"
    (inside / "CMakeLists.txt").write_text("")
    assert first_boot.sdk_option(str(proj), str(inside)) == "-UXBOXRECOMP_DIR"
    assert first_boot.sdk_option(str(proj), str(beside)) == given(beside)
