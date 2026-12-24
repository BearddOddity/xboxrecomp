"""Make tiny made-up Xbox "games", to try the Wiki's steps without a real one.

    python3 wiki/testgame.py OUT_DIR

Writes two Xbox disc images to OUT_DIR:

    crashes.iso    a game that crashes
    waits.iso      a game that gets stuck

Every byte in them is written here by hand; nothing comes from a real game.
They do what real games do on their first runs, so the pages about first runs
can be followed on them and compared with what they promise.

The one that crashes:
  * calls a function that the tools can't see (the address is worked out while
    the program runs), so the log says "Failed to resolve VA", and recompile.cmd
    has a function to add;
  * then follows a pointer that was never set (0xCDCDCDCD), so the log says
    "[CRASH]", and src/recomp_manual.c has something to fix.

The one that gets stuck waits for the graphics chip, with the same instructions
as Microsoft's graphics library, until the graphics wait on Fix-a-Problem is
answered.
"""

import struct
import sys
from pathlib import Path

BASE = 0x00010000
PAGE = 0x1000
RETAIL_ENTRY_KEY = 0xA8FC57AB   # how an XBE stores its entry point
CODE, DATA = 0x06, 0x03         # section flags: loaded at the start, and code or writable
HIDE = 0x12345678               # hides the missed function's address

SECTOR = 2048
XISO_MAGIC = b"MICROSOFT*XBOX*MEDIA"


def call(here, target):
    """The five bytes of `call target`, placed at address here."""
    return b"\xe8" + struct.pack("<i", target - (here + 5))


def pad(code, size=16):
    return code + b"\xcc" * (-len(code) % size)


def make_xbe(title, entry, sections):
    """sections: [(name, address, flags, bytes)], each on its own page."""
    header = bytearray(PAGE)
    body = b""

    def put(offset, value):
        struct.pack_into("<I", header, offset, value & 0xFFFFFFFF)

    certificate, table, names = 0x200, 0x400, 0x600
    end = max(address + len(data) for _, address, _, data in sections)
    header[0:4] = b"XBEH"
    put(0x0104, BASE)                       # where the file is loaded
    put(0x0108, PAGE)                       # size of these headers
    put(0x010C, end - BASE)                 # size of the whole image
    put(0x0110, 0x178)                      # size of the image header
    put(0x0118, BASE + certificate)
    put(0x011C, len(sections))
    put(0x0120, BASE + table)
    put(0x0128, entry ^ RETAIL_ENTRY_KEY)
    put(0x013C, BASE)
    put(0x0140, end - BASE)
    put(certificate, 0x1D0)
    put(certificate + 0x08, 0x12345678)     # title ID
    header[certificate + 0x0C:certificate + 0x0C + 2 * len(title)] = title.encode("utf-16-le")
    for name, address, flags, data in sections:
        put(table + 0x00, flags)
        put(table + 0x04, address)
        put(table + 0x08, len(data))
        put(table + 0x0C, PAGE + len(body))
        put(table + 0x10, len(data))
        put(table + 0x14, BASE + names)
        header[names:names + len(name) + 1] = name.encode() + b"\0"
        table += 0x38
        names += 16
        body += data + b"\0" * (-len(data) % PAGE)
    return bytes(header) + body


def game_that_crashes():
    start = 0x00011000
    adds_seven, bad_pointer, missed = start + 32, start + 48, start + 64

    code = bytes.fromhex("558bec")                                  # push ebp; mov ebp, esp
    code += call(start + len(code), adds_seven)
    code += b"\xb8" + struct.pack("<I", missed ^ HIDE)              # mov eax, hidden address
    code += b"\x35" + struct.pack("<I", HIDE)                       # xor eax, HIDE
    code += bytes.fromhex("ffd0")                                   # call eax
    code += bytes.fromhex("b9cdcdcdcd")                             # mov ecx, 0xCDCDCDCD
    code += call(start + len(code), bad_pointer)
    code += bytes.fromhex("5dc3")                                   # pop ebp; ret
    code = pad(code)
    assert start + len(code) == adds_seven
    code += pad(bytes.fromhex("558bec" "83c007" "5dc3"))            # add eax, 7
    assert start + len(code) == bad_pointer
    # mov eax, [ecx+8], then a little arithmetic to fill its 16 bytes. With no
    # padding after it, nothing shows where the missed function starts.
    code += bytes.fromhex("558bec" "8b4108" "83c001" "83c001" "8bc0" "5dc3")
    assert start + len(code) == missed
    code += pad(bytes.fromhex("33c0" "83c007" "c3"))                # xor eax, eax; add eax, 7
    return make_xbe("Wiki test game", start, [(".text", start, CODE, code)])


def game_that_waits():
    start, wait, data = 0x00011000, 0x00012000, 0x00013000
    device = data + 0x10
    done = 0x80100000       # in the part of memory that the graphics chip can write; starts as 0

    code = bytes.fromhex("558bec")
    code += call(start + len(code), wait)
    code += bytes.fromhex("5dc3")

    library = bytes.fromhex("56" "8b35") + struct.pack("<I", data)  # push esi; mov esi, [device pointer]
    library += bytes.fromhex("8b4630" "8b08")                       # mov eax, [esi+30h]; mov ecx, [eax]
    library += bytes.fromhex("8b462c" "8bd0" "2bd1")                # mov eax, [esi+2Ch]; mov edx, eax; sub edx, ecx
    library += bytes.fromhex("75f2" "5ec3")                         # jnz back to the first mov; pop esi; ret

    values = bytearray(0x80)
    struct.pack_into("<I", values, 0x00, device)
    struct.pack_into("<I", values, device - data + 0x2C, 5)         # work handed to the graphics chip
    struct.pack_into("<I", values, device - data + 0x30, done)      # where it reports what is finished
    return make_xbe("Wiki test game", start, [(".text", start, CODE, pad(code)),
                                             ("D3D", wait, CODE, pad(library)),
                                             (".data", data, DATA, bytes(values))])


def make_iso(files):
    """A minimal Xbox disc image (XDVDFS) with files in its top folder."""
    root_sector, sector = 33, 34
    root, blobs = b"", {}
    for name, data in files:
        raw = name.encode("ascii")
        entry = struct.pack("<HHIIBB", 0, 0, sector, len(data), 0, len(raw)) + raw
        root += entry + b"\0" * (-len(entry) % 4)
        blobs[sector] = data
        sector += max(1, -(-len(data) // SECTOR))
    image = bytearray((sector + 2) * SECTOR)
    image[32 * SECTOR:32 * SECTOR + len(XISO_MAGIC)] = XISO_MAGIC
    struct.pack_into("<II", image, 32 * SECTOR + 0x14, root_sector, SECTOR)
    image[root_sector * SECTOR:root_sector * SECTOR + len(root)] = root
    for where, data in blobs.items():
        image[where * SECTOR:where * SECTOR + len(data)] = data
    return bytes(image)


def main(argv):
    if len(argv) != 2 or argv[1].startswith("-"):
        print(__doc__.strip())
        return 0 if len(argv) == 2 else 2
    out = Path(argv[1])
    out.mkdir(parents=True, exist_ok=True)
    for name, game in (("crashes.iso", game_that_crashes()), ("waits.iso", game_that_waits())):
        (out / name).write_bytes(make_iso([("default.xbe", game), ("intro.xmv", b"not a movie"),
                                           ("settings.ini", b"[game]\r\n")]))
        print("wrote %s" % (out / name))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
