"""templates/new-game/start.py, and the ways to start a game repo that end in it."""

from __future__ import annotations

import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

from tools import new_game
from tools.test_new_game import _fake_xbe

ROOT = Path(__file__).resolve().parents[1]
TEMPLATE = ROOT / "templates" / "new-game"
TEMPLATE_REPO = ("README.md", ".gitignore", "start.py")   # what the GitHub template repo holds

# Stand-ins for the two tools that need a real PC and a real game.
STUB = """import json, os, sys
with open(os.environ["START_LOG"], "a") as fh:
    fh.write(json.dumps([%r] + sys.argv[1:]) + "\\n")
sys.exit(int(os.environ.get(%r, "0")))
"""


def git(repo, *args):
    res = subprocess.run(["git", "-C", str(repo), *args], capture_output=True, text=True)
    assert res.returncode == 0, res.stderr
    return res.stdout.strip()


def commit(repo, message="x"):
    git(repo, "add", "-A")
    git(repo, "commit", "-qm", message)
    return git(repo, "rev-parse", "HEAD")


@pytest.fixture
def world(tmp_path, monkeypatch):
    """An SDK on a "server", a game folder, and git set up for local paths."""
    for i, (key, value) in enumerate([("protocol.file.allow", "always"), ("user.name", "t"),
                                      ("user.email", "t@t"), ("init.defaultBranch", "main")]):
        monkeypatch.setenv("GIT_CONFIG_KEY_%d" % i, key)
        monkeypatch.setenv("GIT_CONFIG_VALUE_%d" % i, value)
    monkeypatch.setenv("GIT_CONFIG_COUNT", "4")
    monkeypatch.setenv("START_LOG", str(tmp_path / "calls.log"))
    sdk = tmp_path / "server" / "sdk"
    (sdk / "tools").mkdir(parents=True)
    for name in ("__init__.py", "new_game.py", "env_table.py"):
        shutil.copy(ROOT / "tools" / name, sdk / "tools" / name)
    shutil.copytree(ROOT / "tools" / "xbe_parser", sdk / "tools" / "xbe_parser",
                    ignore=shutil.ignore_patterns("__pycache__"))
    shutil.copytree(TEMPLATE, sdk / "templates" / "new-game",
                    ignore=shutil.ignore_patterns("__pycache__"))
    (sdk / "docs" / "runtime").mkdir(parents=True)
    shutil.copy(ROOT / "docs" / "runtime" / "environment-variables.md", sdk / "docs" / "runtime")
    (sdk / "tools" / "setup_check.py").write_text(STUB % ("setup_check", "SETUP_FAILS"))
    (sdk / "tools" / "first_boot.py").write_text(STUB % ("first_boot", "BOOT_FAILS"))
    (sdk / "CMakeLists.txt").write_text("# sdk\n")
    (sdk / ".gitignore").write_text("__pycache__/\n")
    git(sdk, "init", "-q", "-b", "contribution")
    commit(sdk)
    # capstone is "installed": start.py would go and get it
    (tmp_path / "py").mkdir()
    (tmp_path / "py" / "capstone.py").write_text("")
    monkeypatch.setenv("PYTHONPATH", str(tmp_path / "py"))
    game = tmp_path / "My Game Files"
    game.mkdir()
    _fake_xbe(game / "default.xbe")
    return tmp_path


def point_at(world, start):
    """start.py's SDK_URL is a real address: send this copy to the test server."""
    text = start.read_text(encoding="utf-8")
    line = "SDK_URL = %s" % json.dumps(str(world / "server" / "sdk"))
    text, n = re.subn(r'^SDK_URL = .*$', lambda _: line, text, flags=re.M)     # backslashes on Windows
    assert n == 1
    start.write_text(text, encoding="utf-8")


def template_repo(world, name="my-game"):
    """A repo as GitHub's "Use this template" makes it, cloned to PCs/<name>."""
    made = world / "github" / name
    made.mkdir(parents=True)
    for item in TEMPLATE_REPO:
        shutil.copy(TEMPLATE / item, made / item)
    point_at(world, made / "start.py")
    git(made, "init", "-q")
    commit(made, "Initial commit")
    pc = world / "pc1" / name
    git(world, "clone", "-q", str(made), str(pc))
    return pc


def start(world, project, *args, ok=True):
    res = subprocess.run([sys.executable, str(project / "start.py"), *args], cwd=world,
                         stdin=subprocess.DEVNULL, capture_output=True, text=True)
    assert (res.returncode == 0) == ok, res.stdout + res.stderr
    return res.stdout + res.stderr


def boot(world, project, *args, **kw):
    return start(world, project, "--game-dir", str(world / "My Game Files"), *args, **kw)


def calls(world):
    log = world / "calls.log"
    return [json.loads(line) for line in log.read_text().splitlines()] if log.exists() else []


def test_template_repo_to_first_boot_in_one_command(world):
    pc = template_repo(world)
    boot(world, pc, "--final-secs", "300")
    main_c = (pc / "src" / "main.c").read_text()
    assert "#define YOUR_GAME_ENTRY_POINT   0x00012345" in main_c
    assert "project(my_game_recomp C)" in (pc / "CMakeLists.txt").read_text()
    assert "\nRECOMP_FB_WINDOW=1\n" in (pc / "recomp.env").read_text()
    readme = (pc / "README.md").read_text()
    assert readme.startswith("# Test: Game\n") and "Use this template" not in readme
    toml = (pc / "game.toml").read_text()
    assert 'commit = "%s"' % git(world / "server" / "sdk", "rev-parse", "HEAD") in toml
    assert 'branch = "contribution"' in toml
    # no submodule, and git does not see the clone
    assert not (pc / ".gitmodules").exists()
    assert "xboxrecomp" not in git(pc, "status", "--short", "--untracked-files=all")
    game = str(world / "My Game Files")
    assert [c[0] for c in calls(world)] == ["setup_check", "first_boot"]
    assert calls(world)[1] == ["first_boot", str(pc), "--game-dir", game, "--final-secs", "300"]


def test_a_second_run_keeps_edits(world):
    pc = template_repo(world)
    boot(world, pc)
    for name in ("src/main.c", "recomp.env", "game.toml", "README.md", "CMakeLists.txt"):
        with open(pc / name, "a") as fh:
            fh.write("# mine\n")
    before = {p: p.read_bytes() for p in pc.rglob("*") if p.is_file() and ".git" not in p.parts
              and "xboxrecomp" not in p.parts}
    boot(world, pc)
    assert before == {p: p.read_bytes() for p in before}


def test_another_pc_gets_the_pinned_sdk(world):
    pc = template_repo(world)
    boot(world, pc)
    pinned = git(pc / "xboxrecomp", "rev-parse", "HEAD")
    commit(pc)
    server = world / "server" / "sdk"
    (server / "new.txt").write_text("newer\n")
    assert commit(server) != pinned
    other = world / "pc2" / "my-game"
    git(world, "clone", "-q", str(pc), str(other))
    boot(world, other)
    assert git(other / "xboxrecomp", "rev-parse", "HEAD") == pinned
    assert git(other, "status", "--short") == ""


def test_update_moves_the_sdk_and_the_pin(world):
    pc = template_repo(world)
    boot(world, pc)
    old_toml = (pc / "game.toml").read_text()
    old = git(pc / "xboxrecomp", "rev-parse", "HEAD")
    server = world / "server" / "sdk"
    (server / "new.txt").write_text("newer\n")
    new = commit(server)
    start(world, pc, "--update")
    assert git(pc / "xboxrecomp", "rev-parse", "HEAD") == new
    # only [toolkit]'s commit changes: [cli] has one too
    assert (pc / "game.toml").read_text() == old_toml.replace(old, new)


def test_update_never_drops_local_sdk_commits(world):
    pc = template_repo(world)
    boot(world, pc)
    (pc / "xboxrecomp" / "fix.txt").write_text("mine\n")
    mine = commit(pc / "xboxrecomp")
    server = world / "server" / "sdk"
    (server / "new.txt").write_text("newer\n")
    commit(server)
    toml = (pc / "game.toml").read_text()
    start(world, pc, "--update", ok=False)
    assert git(pc / "xboxrecomp", "rev-parse", "HEAD") == mine
    assert (pc / "game.toml").read_text() == toml


def test_hand_copy_uses_the_sdk_beside_it(world):
    git(world, "clone", "-q", str(world / "server" / "sdk"), str(world / "pc1" / "xboxrecomp"))
    dest = world / "pc1" / "my-game"
    shutil.copytree(TEMPLATE, dest, ignore=shutil.ignore_patterns("__pycache__"))
    boot(world, dest)
    assert (dest / ".git").exists()
    assert not (dest / "xboxrecomp").exists() and not (dest / "game.toml").exists()
    # filled in like the other routes
    assert "0x00012345" in (dest / "src" / "main.c").read_text()
    assert "project(my_game_recomp C)" in (dest / "CMakeLists.txt").read_text()
    assert (dest / "recomp.env").exists()


def test_contributor_repo_cloned_without_recursive(world):
    dest = world / "pc1" / "my-game"
    fork = world / "server" / "sdk"
    assert new_game.main([str(dest), "--fork", str(fork)]) == 0
    commit(dest)
    other = world / "pc2" / "my-game"
    git(world, "clone", "-q", str(dest), str(other))
    assert not (other / "xboxrecomp" / "CMakeLists.txt").exists()
    boot(world, other)
    assert (other / "xboxrecomp" / "CMakeLists.txt").exists()
    # the submodule is the pin: no second one, and no ignore line for it
    assert not (other / "game.toml").exists()
    assert "/xboxrecomp/" not in (other / ".gitignore").read_text()


def test_fork_turns_the_clone_into_the_submodule(world, capsys):
    pc = template_repo(world)
    boot(world, pc)
    fork = world / "server" / "fork"
    git(world, "clone", "-q", "--bare", str(world / "server" / "sdk"), str(fork))
    (pc / "xboxrecomp" / "fix.txt").write_text("mine\n")
    mine = commit(pc / "xboxrecomp")
    assert new_game.main([str(pc), "--fork", str(fork)]) == 0
    out = capsys.readouterr().out
    assert "your fork does not have the SDK commit" in out
    assert "remote add origin" not in out          # it has one: the template clone's
    assert git(pc, "ls-files", "-s", "xboxrecomp").split()[:2] == ["160000", mine]
    assert str(fork) in (pc / ".gitmodules").read_text().replace("\\\\", "\\")
    assert git(pc / "xboxrecomp", "remote", "get-url", "origin") == str(fork)
    assert "xboxrecomp" not in (pc / ".gitignore").read_text()
    boot(world, pc)                                 # and start.py takes it as one
    assert "xboxrecomp" not in (pc / ".gitignore").read_text()
    # a submodule already: a second --fork is refused before it changes anything
    assert new_game.main([str(pc), "--fork", str(world / "server" / "sdk")]) == 1
    assert "not adding the submodule" in capsys.readouterr().err
    assert git(pc / "xboxrecomp", "remote", "get-url", "origin") == str(fork)


def is_submodule_of(pc, url):
    assert git(pc, "ls-files", "-s", "xboxrecomp").split()[0] == "160000"
    assert str(url) in (pc / ".gitmodules").read_text().replace("\\\\", "\\")
    assert "/xboxrecomp/" not in (pc / ".gitignore").read_text().splitlines()


def test_submodule_route_in_one_command(world):
    # a sibling clone is not the submodule: the fork is still fetched
    git(world, "clone", "-q", str(world / "server" / "sdk"), str(world / "pc1" / "xboxrecomp"))
    fork = world / "server" / "fork"
    git(world, "clone", "-q", "--bare", str(world / "server" / "sdk"), str(fork))
    git(fork, "branch", "-m", "contribution", "main")    # a fork without SDK_BRANCH
    pc = template_repo(world)
    boot(world, pc, "--submodule", str(fork))
    is_submodule_of(pc, fork)
    assert not (pc / "game.toml").exists()
    assert "0x00012345" in (pc / "src" / "main.c").read_text()
    assert [c[0] for c in calls(world)] == ["setup_check", "first_boot"]
    commit(pc)
    boot(world, pc, "--submodule", str(fork))            # given again: nothing to do
    assert git(pc, "status", "--short") == ""
    other = world / "pc2" / "my-game"                    # and another PC needs no option
    git(world, "clone", "-q", str(pc), str(other))
    boot(world, other)
    assert git(other, "status", "--short") == ""


def test_no_submodule_route_becomes_the_submodule_route(world):
    pc = template_repo(world)
    boot(world, pc)
    pinned = git(pc / "xboxrecomp", "rev-parse", "HEAD")
    commit(pc)
    sdk = world / "server" / "sdk"
    (sdk / "new.txt").write_text("newer\n")
    commit(sdk)
    other = world / "pc2" / "my-game"                    # no SDK here yet, only its pin
    git(world, "clone", "-q", str(pc), str(other))
    for project in (pc, other):
        boot(world, project, "--submodule", str(sdk))
        is_submodule_of(project, sdk)
        assert git(project / "xboxrecomp", "rev-parse", "HEAD") == pinned


def test_submodule_added_by_hand_to_the_template_repo(world):
    pc = template_repo(world)
    git(pc, "submodule", "add", "-q", str(world / "server" / "sdk"), "xboxrecomp")
    boot(world, pc)
    is_submodule_of(pc, world / "server" / "sdk")
    assert "0x00012345" in (pc / "src" / "main.c").read_text()


def test_no_game_files_stops_before_anything(world):
    pc = template_repo(world)
    out = start(world, pc, ok=False)
    assert "no default.xbe" in out
    assert "no default.xbe" in start(world, pc, "--game-dir", str(world), ok=False)
    assert sorted(p.name for p in pc.iterdir()) == sorted([".git", *TEMPLATE_REPO])


def test_game_folder_is_found_and_the_xbe_itself_is_accepted(world):
    pc = template_repo(world)
    start(world, pc, "--game-dir", str(world / "My Game Files" / "default.xbe"))
    shutil.copytree(world / "My Game Files", pc / "game")
    start(world, pc)
    assert [c[3] for c in calls(world) if c[0] == "first_boot"] == [
        str(world / "My Game Files"), str(pc / "game")]


def test_any_spelling_of_the_xbe_and_a_home_folder(world, monkeypatch):
    """Linux keeps Default.xbe and default.xbe apart; the console does not."""
    files = world / "My Game Files"
    (files / "default.xbe").rename(files / "DEFAULT.xbe")
    pc = template_repo(world)
    monkeypatch.setenv("HOME", str(world))
    monkeypatch.setenv("USERPROFILE", str(world))
    start(world, pc, "--game-dir", "'~/My Game Files'")
    assert calls(world)[0][1:3] == ["--xbe", str(files / "DEFAULT.xbe")]
    assert "0x00012345" in (pc / "src" / "main.c").read_text()
    if os.name != "nt":         # as Terminal on macOS pastes a dragged folder
        start(world, pc, "--game-dir", str(files).replace(" ", "\\ "))
    files.rename(pc / "game")
    start(world, pc)
    assert calls(world)[-1][3] == str(pc / "game")


@pytest.fixture
def start_py():
    spec = importlib.util.spec_from_file_location("start_py", TEMPLATE / "start.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


@pytest.mark.parametrize("have, venv_works, does", [
    ("none", True, ["venv", "pip"]),
    ("none", False, ["venv"]),              # Debian without python3-venv
    ("removed", True, ["venv", "pip"]),     # its Python was upgraded away
    ("empty", True, ["pip"]),
    ("ready", True, []),
])
def test_capstone_goes_into_a_venv_of_the_sdk(start_py, tmp_path, monkeypatch, have, venv_works, does):
    """Many Linux and macOS Pythons refuse pip install: nobody has to know that."""
    exe = os.path.join(str(tmp_path), ".venv", *(("Scripts", "python.exe") if os.name == "nt"
                                                 else ("bin", "python3")))
    done = []

    def run(cmd, **kw):
        assert cmd[0] == exe
        if have == "none":
            raise FileNotFoundError(exe)
        return subprocess.CompletedProcess(cmd, {"removed": 1, "empty": int("capstone" in cmd[2]),
                                                 "ready": 0}[have])

    def call(cmd):
        done.append(cmd[2])
        if cmd[2] == "venv":
            assert cmd[0] == sys.executable and cmd[-1] == str(tmp_path / ".venv")
            return 0 if venv_works else 1
        assert cmd[0] == exe and cmd[-1] == "capstone"
        return 0
    monkeypatch.setattr(start_py.importlib.util, "find_spec", lambda name: None)
    monkeypatch.setattr(start_py.subprocess, "run", run)
    monkeypatch.setattr(start_py.subprocess, "call", call)
    assert start_py.sdk_python(str(tmp_path)) == (exe if venv_works else sys.executable)
    assert done == does


def test_a_python_with_capstone_is_used_as_it_is(start_py, tmp_path, monkeypatch):
    monkeypatch.setattr(start_py.importlib.util, "find_spec", lambda name: object())
    assert start_py.sdk_python(str(tmp_path)) == sys.executable
    assert list(tmp_path.iterdir()) == []


def test_failed_setup_check_stops_before_the_fill(world, monkeypatch):
    pc = template_repo(world)
    monkeypatch.setenv("SETUP_FAILS", "1")
    boot(world, pc, ok=False)
    assert [c[0] for c in calls(world)] == ["setup_check"]
    assert not (pc / "src").exists()


def test_failed_boot_is_a_failed_start(world, monkeypatch):
    pc = template_repo(world)
    monkeypatch.setenv("BOOT_FAILS", "1")
    assert "Done." not in boot(world, pc, ok=False)


def test_new_game_fills_a_repo_just_made_on_github(world):
    dest = world / "my-game"
    dest.mkdir()
    git(dest, "init", "-q")
    (dest / "README.md").write_text("# mine\n")
    (dest / "LICENSE").write_text("mine\n")
    (dest / ".gitignore").write_text("*.obj\nmine/")      # GitHub's, no last newline
    xbe = world / "My Game Files" / "default.xbe"
    assert new_game.main([str(dest), "--xbe", str(xbe)]) == 0
    assert (dest / "README.md").read_text() == "# mine\n"
    assert "0x00012345" in (dest / "src" / "main.c").read_text()
    ignores = (dest / ".gitignore").read_text().splitlines()
    assert "mine/" in ignores and "*.xbe" in ignores and ignores.count("*.obj") == 1


def test_new_game_refuses_a_repo_with_other_work_in_it(world):
    dest = world / "my-game"
    dest.mkdir()
    git(dest, "init", "-q")
    (dest / "notes.txt").write_text("x\n")
    xbe = world / "My Game Files" / "default.xbe"
    assert new_game.main([str(dest), "--xbe", str(xbe)]) == 1
    assert sorted(p.name for p in dest.iterdir()) == [".git", "notes.txt"]


def test_template_keeps_game_files_and_frames_out_of_git(tmp_path):
    shutil.copy(TEMPLATE / ".gitignore", tmp_path)
    git(tmp_path, "init", "-q")
    paths = ["game/data/a.bin", "game_files/b.bin", "default.xbe", "src/recomp/gen/recomp_0000.c",
             "first_boot/round1/logs/best_frame.bmp", "env_probe/x.log", "build_watch.log",
             "xbox_kernel.log"]
    assert git(tmp_path, "check-ignore", *paths).splitlines() == paths


def test_game_files_git_would_commit_stop_the_start(world):
    pc = template_repo(world)
    for name in ("My Game", "game"):
        shutil.copytree(world / "My Game Files", pc / name)
    text = start(world, pc, "--game-dir", str(pc / "My Game"), ok=False)
    assert "would commit your game files" in text and calls(world) == []
    shutil.copy(world / "My Game Files" / "default.xbe", pc / "default.xbe")
    assert "would commit" in start(world, pc, "--game-dir", str(pc), ok=False)
    (pc / "default.xbe").unlink()
    shutil.rmtree(pc / "My Game")
    start(world, pc, "--game-dir", str(pc / "game"))       # ignored: fine
