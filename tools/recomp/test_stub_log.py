"""RECOMP_STUB_LOG: an unresolved stub names itself the first time it runs.

A stub skips whatever code really lives at its address, so reaching one is a
likely cause of a stall or a wrong result far away. The emitted stubs log the
stub address, the return address and esp once per stub when RECOMP_STUB_LOG
is set, and stay silent otherwise. The run half compiles the generated stub
file against a minimal recomp_types.h and skips itself without a C compiler.
"""

import json
import os
import shutil
import subprocess
import sys
import tempfile

import pytest

from tools.recomp.lifter import Lifter
from tools.recomp.translator import BatchTranslator


CALLER = 0x00120000
MISSING = 0x00130000


class _FakeTranslator:
    def __init__(self):
        self.owned_function_starts = set()
        self.lifter = Lifter()
        self.lifter.referenced_calls = {MISSING: f"sub_{MISSING:08X}"}

    def translate_function(self, addr, func_info):
        return f"void {func_info['name']}(void) {{}}"

    def _stub_ret_bytes(self, addr):
        return 8

    def _stub_epilogue(self, addr):
        return None


def _emit(output_dir, calls_missing=True):
    batch = BatchTranslator.__new__(BatchTranslator)
    batch.translator = _FakeTranslator()
    if not calls_missing:
        batch.translator.lifter.referenced_calls = {}
    batch.translate_batch_split(
        [(CALLER, {"name": f"sub_{CALLER:08X}"})], output_dir)
    if not calls_missing:
        return None
    with open(os.path.join(output_dir, "recomp_stubs_unresolved.c")) as f:
        return f.read()


def test_stub_calls_the_one_shot_log_and_still_pops():
    with tempfile.TemporaryDirectory() as out:
        stubs = _emit(out)
    assert 'getenv("RECOMP_STUB_LOG")' in stubs
    assert (f"void sub_{MISSING:08X}(void) {{ RECOMP_STUB_HIT(0x{MISSING:08X}u); "
            "g_esp += 12;") in stubs


_TYPES_H = r"""
#include <stdint.h>
static uint8_t g_stack[64];
static uint32_t g_esp = 16;
#define MEM32(a) (*(uint32_t *)(g_stack + (a)))
"""

_MAIN_C = r"""
#include "recomp_stubs_unresolved.c"
int main(void)
{
    MEM32(16) = 0x00120005u;
    sub_00130000();
    g_esp = 16;
    sub_00130000();
    return g_esp == 28 ? 0 : 1;
}
"""


def _cc():
    for cc in ("clang", "gcc", "cc"):
        if shutil.which(cc):
            return shutil.which(cc)
    return None


@pytest.mark.skipif(_cc() is None, reason="no C compiler on PATH")
@pytest.mark.parametrize("value, lines", [(None, 0), ("0", 0), ("1", 1)])
def test_stub_logs_once_only_when_asked(value, lines):
    with tempfile.TemporaryDirectory() as out:
        _emit(out)
        with open(os.path.join(out, "recomp_types.h"), "w") as f:
            f.write(_TYPES_H)
        with open(os.path.join(out, "main.c"), "w") as f:
            f.write(_MAIN_C)
        exe = os.path.join(out, "stub_log")
        subprocess.run([_cc(), "-o", exe, os.path.join(out, "main.c")],
                       check=True, cwd=out)
        env = dict(os.environ)
        env.pop("RECOMP_STUB_LOG", None)
        if value is not None:
            env["RECOMP_STUB_LOG"] = value
        run = subprocess.run([exe], env=env, capture_output=True, text=True)
    assert run.returncode == 0
    logged = [l for l in run.stderr.splitlines() if l.startswith("[STUB]")]
    assert len(logged) == lines
    if lines:
        assert logged[0] == ("[STUB] unresolved 0x00130000 reached, "
                             "return 0x00120005 esp 0x00000010")


def test_the_stub_file_goes_when_nothing_is_unresolved_any_more():
    # it defined functions that were found since: two definitions at link
    with tempfile.TemporaryDirectory() as out:
        _emit(out)
        _emit(out, calls_missing=False)
        assert not os.path.exists(os.path.join(out, "recomp_stubs_unresolved.c"))
        assert os.path.exists(os.path.join(out, "recomp_0000.c"))


@pytest.mark.parametrize("own", [True, False])
def test_an_own_function_the_detector_missed_gets_no_stub(tmp_path, own):
    """The one it calls is not in functions.json; the project wrote it by hand."""
    root = os.path.join(os.path.dirname(__file__), "..", "..")
    with open(os.path.join(root, "tools", "conformance", "test.xbe"), "rb") as f:
        xbe = bytearray(f.read())
    xbe[0x1000:0x1006] = bytes.fromhex("e80b000000c3")      # 11000: call 11010; ret
    (tmp_path / "default.xbe").write_bytes(xbe)
    (tmp_path / "functions.json").write_text(json.dumps([
        {"start": "0x00011000", "end": "0x00011006", "size": 6, "name": "sub_00011000"}]))
    (tmp_path / "manual.c").write_text(
        "void sub_00011010(void)\n{\n    g_esp += 4;\n}\n"
        "void sub_DEADBEEF(void)\n{\n}\n" if own else "")     # no address of this game
    here = str(tmp_path)
    done = subprocess.run(
        [sys.executable, "-m", "tools.recomp", os.path.join(here, "default.xbe"),
         "--all", "--split", "250", "--disasm-dir", here, "--func-id-dir", here,
         "--abi-dir", here, "--output-dir", here, "--gen-dir", os.path.join(here, "gen"),
         "--exclude-manual", os.path.join(here, "manual.c")],
        cwd=root, capture_output=True, text=True)
    assert done.returncode == 0, done.stderr
    gen = {p.name: p.read_text() for p in (tmp_path / "gen").iterdir()}
    assert ("recomp_stubs_unresolved.c" in gen) != own
    if own:
        assert "void sub_00011010(void);" in gen["recomp_funcs.h"]
        assert "sub_00011010 }" in gen["recomp_dispatch.c"]    # indirect calls get it too
        assert not any("DEADBEEF" in text for text in gen.values())
