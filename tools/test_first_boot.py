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
