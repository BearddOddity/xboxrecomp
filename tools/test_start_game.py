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
        assert (project / ".gitignore").read_text() == (TEMPLATE / ".gitignore").read_text()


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
    ("no pip", True, ["ensurepip", "pip"]),     # what that leaves, once it is installed
    ("no pip", False, ["ensurepip"]),           # and before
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
        return subprocess.CompletedProcess(cmd, {
            "removed": 1, "ready": 0, "empty": int("capstone" in cmd[2]),
            "no pip": int("import" in cmd[2])}[have])

    def call(cmd):
        done.append(cmd[2])
        if cmd[2] == "venv":
            assert cmd[0] == sys.executable and cmd[-1] == str(tmp_path / ".venv")
            return 0 if venv_works else 1
        assert cmd[0] == exe
        return 0 if venv_works or cmd[2] != "ensurepip" else 1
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
    code = tmp_path / "src" / "game" / "fix.c"          # only the game folder at the top
    code.parent.mkdir(parents=True)
    code.write_text("int x;\n")
    assert "src/" in git(tmp_path, "status", "--short")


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


def newer_sdk(world):
    """One more commit on the server's SDK."""
    (world / "server" / "sdk" / "new.txt").write_text("newer\n")
    return commit(world / "server" / "sdk")


def fork_of_the_original(world, *branches):
    """A fork whose default branch is the original's main, without the tools start.py runs."""
    work, fork = world / "work", world / "server" / "fork"
    git(world, "clone", "-q", str(world / "server" / "sdk"), str(work))
    git(work, "checkout", "-q", "--orphan", "main")
    git(work, "rm", "-rqf", "tools/first_boot.py", "tools/setup_check.py")
    commit(work, "original")
    git(world, "init", "-q", "--bare", str(fork))
    git(work, "push", "-q", str(fork), "main", *branches)
    git(fork, "symbolic-ref", "HEAD", "refs/heads/main")
    return fork


def printed_git(out, cwd, first="git "):
    """Run the git commands a message says to run."""
    lines = [line.strip() for line in out.splitlines() if line.startswith("  " + first)]
    assert lines, out
    for line in lines:
        git(cwd, *line.split()[1:])


@pytest.mark.parametrize("on_a_branch", [True, False])
def test_update_never_drops_commits_in_the_submodule(world, on_a_branch):
    pc = template_repo(world)
    boot(world, pc, "--submodule", str(world / "server" / "sdk"))
    commit(pc)
    other = world / "pc2" / "my-game"           # there a submodule is on no branch
    git(world, "clone", "-q", "--recursive", str(pc), str(other))
    sub = (pc if on_a_branch else other) / "xboxrecomp"
    if on_a_branch:
        git(sub, "checkout", "-q", "-b", "fix/mine")
    (sub / "fix.txt").write_text("mine\n")
    mine = commit(sub)
    new = newer_sdk(world)
    out = start(world, sub.parent, "--update", ok=False)
    assert "has commits of its own" in out
    assert git(sub, "rev-parse", "HEAD") == mine and (sub / "fix.txt").exists()
    printed_git(out, sub.parent)                # and what it says to do does it
    assert git(sub, "merge-base", new, "HEAD") == new and (sub / "fix.txt").exists()


def test_a_fork_with_the_tools_on_another_branch(world):
    fork = fork_of_the_original(world, "contribution")
    pc = template_repo(world)
    boot(world, pc, "--submodule", str(fork))
    is_submodule_of(pc, fork)
    assert "branch = contribution" in (pc / ".gitmodules").read_text()
    work = world / "work"
    git(work, "checkout", "-q", "contribution")
    (work / "new.txt").write_text("newer\n")
    new = commit(work)
    git(work, "push", "-q", str(fork), "contribution")
    start(world, pc, "--update")                # not to main, which has no tools
    assert git(pc / "xboxrecomp", "rev-parse", "HEAD") == new


def test_a_fork_without_the_tools_says_how_to_get_them(world):
    fork = fork_of_the_original(world)
    pc = template_repo(world)
    out = boot(world, pc, "--submodule", str(fork), ok=False)
    assert "does not have the tools start.py runs" in out
    printed_git(out, pc)
    boot(world, pc, "--submodule", str(fork))
    is_submodule_of(pc, fork)


def test_a_release_tag_in_game_toml_is_the_pin(world):
    sdk = world / "server" / "sdk"
    git(sdk, "tag", "v1")
    newer_sdk(world)
    git(sdk, "tag", "v2")
    pc = template_repo(world)
    toml = "[toolkit]   # mine\nurl = %s\ntag = '%s'\n"
    (pc / "game.toml").write_text(toml % (json.dumps(str(sdk)), "v1"))
    boot(world, pc)
    assert git(pc / "xboxrecomp", "describe", "--tags") == "v1"
    assert "change its tag" in start(world, pc, "--update", ok=False)
    (pc / "game.toml").write_text(toml % (json.dumps(str(sdk)), "v2"))
    out = boot(world, pc)
    assert "game.toml pins v2" in out
    printed_git(out, pc, "git -C xboxrecomp")
    assert git(pc / "xboxrecomp", "describe", "--tags") == "v2"
    assert "game.toml pins" not in boot(world, pc)


def test_the_sdk_beside_the_project_not_at_the_pin(world):
    pc = template_repo(world)
    boot(world, pc)
    commit(pc)
    other = world / "pc2" / "my-game"
    git(world, "clone", "-q", str(pc), str(other))
    newer_sdk(world)
    git(world, "clone", "-q", str(world / "server" / "sdk"), str(other.parent / "xboxrecomp"))
    out = boot(world, other)
    assert "game.toml pins" in out and not (other / "xboxrecomp").exists()
    printed_git(out, other, "git -C ..")
    assert "game.toml pins" not in boot(world, other)


def test_a_clone_that_stopped_halfway_goes_on(world):
    pc = template_repo(world)
    own = pc / "xboxrecomp"
    git(world, "init", "-q", str(own))          # git clone, stopped before it wrote the rest
    git(own, "config", "remote.origin.url", str(world / "server" / "sdk"))
    boot(world, pc)
    (own / "CMakeLists.txt").unlink()           # and files deleted from one that was done
    (own / "tools" / "first_boot.py").unlink()
    boot(world, pc)
    assert git(own, "status", "--short") == ""
    assert "xboxrecomp" not in git(pc, "status", "--short", "--untracked-files=all")


def test_a_first_submodule_run_that_failed(world, monkeypatch):
    pc = template_repo(world)
    url = str(world / "server" / "sdk")
    monkeypatch.setenv("SETUP_FAILS", "1")
    boot(world, pc, "--submodule", url, ok=False)
    # until it is the submodule, git add -A must not see it
    assert "xboxrecomp" not in git(pc, "status", "--short", "--untracked-files=all")
    monkeypatch.setenv("SETUP_FAILS", "0")
    boot(world, pc, "--submodule", url)
    is_submodule_of(pc, url)


def test_a_zip_of_a_repo_with_the_submodule(world):
    pc = template_repo(world)
    boot(world, pc, "--submodule", str(world / "server" / "sdk"))
    commit(pc)
    unzipped = world / "zip" / "my-game-main"
    unzipped.mkdir(parents=True)
    git(pc, "archive", "--format=zip", "-o", str(world / "my-game.zip"), "HEAD")
    shutil.unpack_archive(str(world / "my-game.zip"), str(unzipped))
    assert "a zip does not say" in boot(world, unzipped)
    is_submodule_of(unzipped, world / "server" / "sdk")
    assert "a zip does not say" not in boot(world, unzipped)


def test_another_fork_for_a_submodule_that_is_there(world):
    pc = template_repo(world)
    boot(world, pc, "--submodule", str(world / "server" / "sdk"))
    commit(pc)
    fork = world / "server" / "fork"
    git(world, "clone", "-q", "--bare", str(world / "server" / "sdk"), str(fork))
    out = boot(world, pc, "--submodule", str(fork), ok=False)
    printed_git(out, pc)
    is_submodule_of(pc, fork)
    boot(world, pc, "--submodule", str(fork))


def test_a_repo_with_files_of_its_own_gets_the_project_around_them(world):
    pc = template_repo(world)
    for name in ("docs/plan.md", ".github/FUNDING.yml", "notes.txt"):
        (pc / name).parent.mkdir(exist_ok=True)
        (pc / name).write_text("mine\n")
    commit(pc)
    boot(world, pc)
    assert (pc / "notes.txt").read_text() == "mine\n"
    assert "0x00012345" in (pc / "src" / "main.c").read_text()


def test_not_inside_the_sdk_itself(world):
    sdk = world / "pc1" / "xboxrecomp"
    git(world, "clone", "-q", str(world / "server" / "sdk"), str(sdk))
    out = boot(world, sdk / "templates" / "new-game", ok=False)
    assert "Copy this folder" in out and git(sdk, "status", "--short") == ""


def test_an_sdk_without_the_tools_is_too_old(world):
    pc = template_repo(world)
    old = pc.parent / "xboxrecomp"
    fork_of_the_original(world)
    git(world, "clone", "-q", str(world / "work"), str(pc / "xboxrecomp"))
    out = boot(world, pc, ok=False)
    assert "too old" in out and "start.py --update" in out and calls(world) == []
    # beside the project it is somebody's own: start.py gets another one
    shutil.move(str(pc / "xboxrecomp"), str(old))
    boot(world, pc)
    assert git(pc / "xboxrecomp", "rev-parse", "--abbrev-ref", "HEAD") == "contribution"


def test_a_password_in_the_sdk_address_stays_on_this_pc(world):
    pc = template_repo(world)
    boot(world, pc)
    (pc / "game.toml").unlink()
    (pc / "CMakeLists.txt").unlink()            # as before the first fill
    git(pc / "xboxrecomp", "remote", "set-url", "origin", "https://me:secret@example.com/sdk.git")
    boot(world, pc)
    toml = (pc / "game.toml").read_text()
    assert 'url = "https://example.com/sdk.git"' in toml and "secret" not in toml


def test_game_files_git_has_already(world):
    pc = template_repo(world)
    shutil.copytree(world / "My Game Files", pc / "game")
    git(pc, "add", "-f", "game")
    git(pc, "commit", "-qm", "oops")
    out = start(world, pc, ok=False)
    assert "keeps your game files in this repo already" in out
    for line in ("git rm -r -q --cached game", 'git commit -m "Take the game files out"'):
        assert "  " + line in out
    git(pc, "rm", "-r", "-q", "--cached", "game")
    git(pc, "commit", "-qm", "Take the game files out")
    start(world, pc)
    assert (pc / "game" / "default.xbe").exists() and git(pc, "ls-files", "game") == ""


@pytest.mark.parametrize("link", [False, pytest.param(True, marks=pytest.mark.skipif(
    os.name == "nt", reason="links need more rights on Windows"))])
def test_the_game_folder_is_ignored_whatever_gitignore_says(world, link):
    pc = template_repo(world)
    if link:                                    # "game/" does not match a link
        (pc / ".gitignore").write_text("game/")
        (pc / "game").symlink_to(world / "My Game Files")
    else:                                       # GitHub's own .gitignore, say
        (pc / ".gitignore").write_text("*.obj")
        shutil.copytree(world / "My Game Files", pc / "game")
    commit_ignored = git(pc, "status", "--short", "--untracked-files=all")
    assert "game" in commit_ignored
    start(world, pc)
    assert "game" not in [line[3:].split("/")[0] for line in
                          git(pc, "status", "--short", "--untracked-files=all").splitlines()]


def test_the_last_lines_say_what_there_is(world):
    pc = template_repo(world)
    out = boot(world, pc)
    assert "drew no picture yet" in out and "  git push" in out
    for number in (2, 10):
        logs = pc / "first_boot" / ("round%d" % number) / "logs"
        logs.mkdir(parents=True)
        (logs / "best_frame.bmp").write_text("x")
    git(pc, "remote", "remove", "origin")
    out = boot(world, pc)
    assert os.path.join("first_boot", "round10", "logs", "best_frame.bmp") in out
    assert "drew no picture" not in out and "  git push" not in out


def test_the_tools_keep_this_pythons_own_path(start_py, monkeypatch):
    seen = []
    monkeypatch.setenv("PYTHONPATH", "mine")
    monkeypatch.setattr(start_py.subprocess, "call", lambda cmd, **kw: seen.append(kw["env"]) or 0)
    assert start_py.tool("py", "sdk", "setup_check")
    assert seen[0]["PYTHONPATH"] == os.pathsep.join(["sdk", "mine"])


def test_a_title_the_pc_has_no_letters_for(world, monkeypatch):
    """Into a file, Windows prints in its own code page. Plain ASCII stands in for it."""
    _fake_xbe(world / "My Game Files" / "default.xbe", name="ゲーム")
    for name, value in (("LC_ALL", "C"), ("PYTHONCOERCECLOCALE", "0"), ("PYTHONUTF8", "0")):
        monkeypatch.setenv(name, value)
    monkeypatch.delenv("PYTHONIOENCODING", raising=False)
    pc = template_repo(world)
    boot(world, pc)
    assert (pc / "README.md").read_text(encoding="utf-8").startswith("# ゲーム\n")
