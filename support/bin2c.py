#!/usr/bin/env python3
"""bin2c.py <in> <out.c> <symbol> - embed a file as a C byte array
(iSCSIMount carries iscsi.device this way)."""
import sys
data = open(sys.argv[1], "rb").read()
sym = sys.argv[3]
with open(sys.argv[2], "w") as f:
    f.write(f"/* Generated from {sys.argv[1]} by support/bin2c.py. DO NOT EDIT. */\n")
    f.write(f"const unsigned long {sym}_size = {len(data)};\n")
    f.write(f"const unsigned char {sym}[] __attribute__((aligned(4))) = {{\n")
    for i in range(0, len(data), 16):
        f.write("  " + ",".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",\n")
    f.write("};\n")
