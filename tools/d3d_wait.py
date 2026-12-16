"""Find the XDK D3D device pointer, for RECOMP_D3D_DEVICE.

A title on the stock D3D library waits for the GPU by comparing its write
sequence at device+0x2C with the word device+0x30 points to, which only the
GPU moves. In a recompile nothing moves it, so the title sits at its first
fence or ring-space check: alive, files open, no frames. RECOMP_D3D_DEVICE
names the guest global that holds the device pointer, and the runtime then
answers the wait (see docs/technical/d3d8ltcg-device-context.md).

This reads the XBE's code for that wait -- a global loaded into a register,
[reg+0x30] loaded and dereferenced, [reg+0x2C] used nearby -- and prints the
global the most such waits go through:

    py -3 -m tools.d3d_wait game/default.xbe

Nothing here names a game; tools.env_probe runs it itself when it finds
game/default.xbe.
"""

from __future__ import annotations

import argparse
import sys
from collections import Counter

from capstone import CS_ARCH_X86, CS_MODE_32, CS_OP_MEM, CS_OP_REG, Cs

DATA_SECTIONS = {".data", ".data1", ".rdata", ".idata", ".edata", ".reloc", ".tls"}
WINDOW = 16   # instructions between the loads that still count as one wait


def find(code, is_global):
    """code: [(va, bytes)] of executable sections. is_global(va) -> bool.

    Returns [(global_va, waits)], most waits first, for globals that are
    also read at +0x2C (the write sequence) somewhere.
    """
    cs = Cs(CS_ARCH_X86, CS_MODE_32)
    cs.detail = True
    cs.skipdata = True
    waits, seq = Counter(), set()
    for base, data in code:
        dev, sem = {}, {}   # reg -> (global, insn index)
        for i, insn in enumerate(cs.disasm(data, base)):
            if insn.id == 0:          # skipped data
                dev.clear(); sem.clear()
                continue
            new_dev = new_sem = None
            for op in insn.operands:
                if op.type != CS_OP_MEM:
                    continue
                m = op.mem
                got = dev.get(m.base)
                if got and i - got[1] <= WINDOW and not m.index:
                    if m.disp == 0x2C:
                        seq.add(got[0])
                    elif m.disp == 0x30 and insn.mnemonic == "mov":
                        new_sem = got[0]
                got = sem.get(m.base)
                if got and i - got[1] <= WINDOW and m.disp == 0 and not m.index:
                    waits[got[0]] += 1
                    del sem[m.base]
                if (insn.mnemonic == "mov" and not m.base and not m.index
                        and m.segment == 0 and is_global(m.disp & 0xFFFFFFFF)):
                    new_dev = m.disp & 0xFFFFFFFF
            for r in insn.regs_access()[1]:
                dev.pop(r, None); sem.pop(r, None)
            if (new_dev is not None or new_sem is not None) and insn.operands:
                dst = insn.operands[0]
                if dst.type == CS_OP_REG:
                    if new_dev is not None:
                        dev[dst.reg] = (new_dev, i)
                    else:
                        sem[dst.reg] = (new_sem, i)
    return [(g, n) for g, n in waits.most_common() if g in seq]


def find_in_xbe(path):
    from tools.xbe_parser.xbe_parser import SECTION_EXECUTABLE, XBEParser
    xbe = XBEParser(path).parse()
    code = [(s.virtual_addr, xbe.raw_data[s.raw_addr:s.raw_addr + s.raw_size])
            for s in xbe.sections
            if s.flags & SECTION_EXECUTABLE and s.raw_size and s.name not in DATA_SECTIONS]
    spans = [(s.virtual_addr, s.virtual_addr + s.virtual_size) for s in xbe.sections]
    return find(code, lambda va: any(lo <= va < hi for lo, hi in spans))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("xbe", help="the title's default.xbe")
    args = ap.parse_args(argv)
    found = find_in_xbe(args.xbe)
    if not found:
        print("No XDK D3D GPU wait found: the title may not use the stock D3D"
              " library. RECOMP_D3D_DEVICE does not apply.")
        return 1
    for g, n in found[:3]:
        print("0x%08X  %d wait(s) read GPU progress through it" % (g, n))
    print("\nAdd to recomp.env (with RECOMP_PB_EXEC=1 the pushbuffer executor"
          " answers the wait; without it the GPU reads as always caught up):")
    print("RECOMP_D3D_DEVICE=0x%08X" % found[0][0])
    return 0


if __name__ == "__main__":
    sys.exit(main())
