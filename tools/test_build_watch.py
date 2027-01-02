"""tests for tools/build_watch.py: stall detection and slow_chunks.txt."""

from __future__ import annotations

import os
import subprocess
import time

import pytest

from tools import build_watch


def test_stalled_finds_only_old_empty_chunk_objects(tmp_path):
    tmp_path /= "My Game [USA]"         # a name that is no pattern
    rel = tmp_path / "game.dir" / "Release"
    rel.mkdir(parents=True)
    now = time.time()
    for name, size, age in [("recomp_0053.obj", 0, 900), ("recomp_0001.obj", 5, 900),
                            ("recomp_0002.obj", 0, 30), ("main.obj", 0, 900)]:
        p = rel / name
        p.write_bytes(b"x" * size)
        os.utime(p, (now - age, now - age))
    assert build_watch.stalled(str(tmp_path), now - 3600, 600, now) == ["recomp_0053.c"]
    # an empty object from before this build started is not this build's stall
    assert build_watch.stalled(str(tmp_path), now - 60, 600, now) == []


def test_ninja_object_names(tmp_path, monkeypatch):
    """Ninja names the object recomp_0053.c.obj, MSBuild recomp_0053.obj."""
    now = time.time()
    obj = tmp_path / "build" / "recomp_0053.c.obj"
    obj.parent.mkdir()
    obj.write_bytes(b"")
    os.utime(obj, (now - 900, now - 900))
    assert build_watch.stalled(str(tmp_path), now - 3600, 600, now) == ["recomp_0053.c"]

    class Proc:                         # a build that never ends by itself
        returncode = None

        def poll(self):
            return None

        def wait(self, timeout=None):
            pass

    monkeypatch.setattr(build_watch.subprocess, "Popen", lambda *a, **k: Proc())
    monkeypatch.setattr(build_watch.time, "sleep", lambda s: None)
    monkeypatch.setattr(build_watch, "kill_tree", lambda proc: None)
    monkeypatch.setattr(build_watch, "slow_now", lambda *a: ["recomp_0053.c"])
    assert build_watch.build_once(str(tmp_path), "build", "Release", 600, None) == \
        (None, ["recomp_0053.c"])
    assert not obj.exists()             # the empty object would count as built


def test_add_slow_appends_once(tmp_path):
    p = str(tmp_path / "slow_chunks.txt")
    assert build_watch.add_slow(p, ["recomp_0053.c"]) == ["recomp_0053.c"]
    assert build_watch.add_slow(p, ["recomp_0053.c"]) == []
    text = open(p).read()
    assert text.startswith("#") and text.count("recomp_0053.c") == 1
    assert "\nrecomp_0053.c\n" in text     # a line of its own: CMake reads lines whole


def test_kb_field_reads_tasklist_csv():
    from tools.build_watch import kb_field
    assert kb_field('"cl.exe","31220","Console","1","8,620,412 K"') == 8620412
    assert kb_field('INFO: No tasks are running which match the specified criteria.') == 0


PS = """    10:07  524288 /usr/bin/cc -O3 -o x/recomp_0001.c.o -c /p/my game/src/recomp/gen/recomp_0001.c
    10:06 3145728 /usr/lib/cc1 -quiet /p/my game/src/recomp/gen/recomp_0001.c -quiet -dumpbase recomp_0001.c
 01:00:02     100 cc -c /p/my game/src/recomp/gen/recomp_0002.c
2-03:04:05 200 cc -c /p/my game/src/recomp/gen/recomp_dispatch.c
    00:01    1000 cc -c /p/other/src/recomp/gen/recomp_0003.c
    00:01    1000 cc -c /p/my game/src/main.c
  garbage
"""


def test_compiling_reads_ps():
    assert build_watch.compiling("/p/my game/src/recomp/gen", PS) == {
        "recomp_0001.c": (607, 3.0), "recomp_0002.c": (3602, 100 / 1048576),
        "recomp_dispatch.c": (2 * 86400 + 3 * 3600 + 4 * 60 + 5, 200 / 1048576)}


@pytest.mark.skipif(os.name == "nt", reason="Windows goes by the .obj files")
def test_slow_now_goes_by_time_and_memory(monkeypatch):
    monkeypatch.setattr(build_watch, "compiling", lambda gen: {
        "recomp_0001.c": (700, 1.0), "recomp_0002.c": (5, 7.0), "recomp_0003.c": (5, 1.0)})
    assert build_watch.slow_now("p", "build", 0, 600, 6) == ["recomp_0001.c", "recomp_0002.c"]
    assert build_watch.slow_now("p", "build", 0, 600, 0) == ["recomp_0001.c"]


@pytest.mark.skipif(os.name == "nt", reason="MSBuild decides there")
def test_job_count_fits_the_memory(tmp_path):
    tmp_path /= "My Game [USA]"
    tmp_path.mkdir()
    (tmp_path / "recomp_0000.c").write_bytes(b"x" * 10_000_000)     # 1.5 GB to compile
    assert build_watch.job_count(str(tmp_path), cpus=16, ram=16e9) == 8
    assert build_watch.job_count(str(tmp_path), cpus=4, ram=16e9) == 4
    assert build_watch.job_count(str(tmp_path), cpus=16, ram=1e9) == 1
    assert build_watch.job_count(str(tmp_path)) >= 1        # this PC's own numbers


@pytest.mark.skipif(os.name == "nt", reason="taskkill /T does this there")
def test_a_stalled_build_is_stopped_whole_and_built_again(tmp_path, monkeypatch):
    """The real thing with a compiler that hangs on one chunk until it is
    built without optimisation: nothing of the first build may live on."""
    gen = tmp_path / "src" / "recomp" / "gen"
    gen.mkdir(parents=True)
    (gen / "recomp_0000.c").write_text("")
    bin_ = tmp_path / "bin"
    bin_.mkdir()
    (bin_ / "cmake").write_text(                # stands in for cmake, make and cc
        '#!/bin/sh\n[ "$1" = --build ] || exit 0\necho "$@" >> args.txt\n'
        '[ -e slow_chunks.txt ] && exit 0\n'
        'sh -c "sleep 300; : $PWD/src/recomp/gen/recomp_0000.c" &\necho $! > cc.pid\nwait\n')
    (bin_ / "cmake").chmod(0o755)
    monkeypatch.setenv("PATH", "%s:%s" % (bin_, os.environ["PATH"]))
    wait = subprocess.Popen.wait
    monkeypatch.setattr(subprocess.Popen, "wait",       # look after 2 s, not 10
                        lambda self, timeout=None: wait(self, 2 if timeout == 10 else timeout))
    assert build_watch.main([str(tmp_path), "--stall", "0.01", "--jobs", "3"]) == 0
    assert "recomp_0000.c" in (tmp_path / "slow_chunks.txt").read_text()
    assert (tmp_path / "args.txt").read_text().count("--parallel 3") == 2
    with pytest.raises(OSError):
        os.kill(int((tmp_path / "cc.pid").read_text()), 0)


def test_a_listed_chunk_gets_one_more_build_after_configure(tmp_path, monkeypatch, capsys):
    import subprocess
    from tools import build_watch
    (tmp_path / "slow_chunks.txt").write_text("recomp_0006.c\n")   # listed by hand
    monkeypatch.setattr(subprocess, "run", lambda *a, **k: None)
    runs = iter([(None, ["recomp_0006.c"]), (0, [])])
    monkeypatch.setattr(build_watch, "build_once", lambda *a, **k: next(runs))
    assert build_watch.main([str(tmp_path)]) == 0
    runs = iter([(None, ["recomp_0006.c"])] * 2)
    assert build_watch.main([str(tmp_path)]) == 1
    assert "still stalls" in capsys.readouterr().out
