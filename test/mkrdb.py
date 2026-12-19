#!/usr/bin/env python3
"""Make disk images for the iSCSIMount tests.

  mkrdb.py rdb   <out> <MB> [--pfs]   RDB with DH0 (FFS) + DH1 (FFS or PFS3
                                      with a fake LSEG filesystem in the RDB)
  mkrdb.py bare  <out> <MB>           no RDB, "DOS\\3" boot block (whole-disk FFS)
  mkrdb.py empty <out> <MB>           all zeroes
"""
import struct
import sys

BS = 512
END = 0xFFFFFFFF
HEADS, SECS = 16, 63
CYLB = HEADS * SECS


def csum(block, nlongs):
    """Set the checksum longword so the first nlongs longs sum to 0."""
    struct.pack_into(">I", block, 8, 0)
    s = sum(struct.unpack_from(">%dI" % nlongs, block, 0))
    struct.pack_into(">I", block, 8, (-s) & 0xFFFFFFFF)


def rdsk(cyls, partlist, fslist):
    b = bytearray(BS)
    struct.pack_into(">4sIiIIIIII", b, 0, b"RDSK", 64, 0, 7, BS, 0, END, partlist, fslist)
    struct.pack_into(">I", b, 36, END)                 # DriveInit
    for i in range(10, 16):
        struct.pack_into(">I", b, i * 4, END)
    struct.pack_into(">III", b, 64, cyls, SECS, HEADS)  # Cylinders, Sectors, Heads
    struct.pack_into(">II", b, 76, 1, cyls)             # Interleave, Park
    struct.pack_into(">II", b, 128, 0, CYLB - 1)        # RDBBlocksLo/Hi
    struct.pack_into(">III", b, 136, 1, cyls - 1, CYLB)  # LoCyl, HiCyl, CylBlocks
    struct.pack_into(">I", b, 152, 6)                   # HighRDSKBlock
    b[160:168] = b"ISCSITST"
    csum(b, 64)
    return b


def part(name, lowcyl, highcyl, dostype, nxt, flags=0):
    b = bytearray(BS)
    struct.pack_into(">4sIiII", b, 0, b"PART", 64, 0, 7, nxt)
    struct.pack_into(">I", b, 20, flags)
    b[36] = len(name)
    b[37:37 + len(name)] = name.encode()
    env = [16, 128, 0, HEADS, 1, SECS, 2, 0, 0, lowcyl, highcyl, 30, 0, 0x00FFFFFF, 0x7FFFFFFE, 0, dostype]
    struct.pack_into(">%dI" % len(env), b, 128, *env)
    csum(b, 64)
    return b


def fshd(dostype, version, seglist, nxt):
    b = bytearray(BS)
    struct.pack_into(">4sIiII", b, 0, b"FSHD", 64, 0, 7, nxt)
    struct.pack_into(">IIII", b, 32, dostype, version, 0x180, 0)  # DosType Version PatchFlags Type
    struct.pack_into(">IIIIiII", b, 48, 0, 0, 0, 4096, 0, 0, seglist)  # Task..SegListBlocks
    struct.pack_into(">I", b, 76, END)                  # GlobalVec
    csum(b, 64)
    return b


def lseg(data, nxt):
    b = bytearray(BS)
    struct.pack_into(">4sIiII", b, 0, b"LSEG", 128, 0, 7, nxt)
    b[20:20 + len(data)] = data
    csum(b, 128)
    return b


def make_rdb(path, mb, pfs):
    blocks = mb * 2048
    cyls = blocks // CYLB
    img = bytearray(blocks * BS)
    half = cyls // 2
    fslist = END
    if pfs:
        # A fake hunk file: HUNK_HEADER .. HUNK_END, 1000 bytes of code.
        code = struct.pack(">IIIIII", 0x3F3, 0, 1, 0, 0, 250) + struct.pack(">II", 0x3E9, 250) + bytes(1000) + struct.pack(">I", 0x3F2)
        chunks = [code[i:i + 492] for i in range(0, len(code), 492)]
        for i, c in enumerate(chunks):
            nxt = 4 + i if i + 1 < len(chunks) else END
            img[(3 + i) * BS:(4 + i) * BS] = lseg(c, nxt)
        img[2 * BS:3 * BS] = fshd(0x50465303, (19 << 16) | 2, 3, END)
        fslist = 2
    t1 = 0x50465303 if pfs else 0x444F5303
    img[0:BS] = rdsk(cyls, 1, fslist)
    img[1 * BS:2 * BS] = part("DH0", 1, half, 0x444F5303, 10)
    img[10 * BS:11 * BS] = part("DH1", half + 1, cyls - 1, t1, END)
    open(path, "wb").write(img)


def make_bare(path, mb):
    img = bytearray(mb * 2048 * BS)
    img[0:4] = b"DOS\x03"
    open(path, "wb").write(img)


if __name__ == "__main__":
    kind, out, mb = sys.argv[1], sys.argv[2], int(sys.argv[3])
    if kind == "rdb":
        make_rdb(out, mb, "--pfs" in sys.argv)
    elif kind == "bare":
        make_bare(out, mb)
    else:
        open(out, "wb").write(bytes(mb * 2048 * BS))
