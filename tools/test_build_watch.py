"""tests for tools/build_watch.py: stall detection and slow_chunks.txt."""

from __future__ import annotations

import os
import time

from tools import build_watch


def test_stalled_finds_only_old_empty_chunk_objects(tmp_path):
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
