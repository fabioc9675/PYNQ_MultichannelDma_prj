#!/usr/bin/env python3
"""Show (and optionally fix) the width of the PS high-performance ports HP0..HP3.

The FSBL of the image programs these registers for ITS design. Our design drives
HP0 with a 64-bit master; if the FSBL left HP0 in 32-bit mode, the S2MM writes
would be wrong. Bit 0 of AFI_RDCHAN_CTRL / AFI_WRCHAN_CTRL: 1 = 32-bit, 0 = 64-bit.

  sudo python3 hp_ports.py          read only
  sudo python3 hp_ports.py --fix    set HP0 to 64-bit (only with the PL idle)
"""
import mmap
import os
import struct
import sys

AFI_BASE = 0xF8008000          # AFI0 (HP0); AFI n at + n * 0x1000
RDCHAN_CTRL, WRCHAN_CTRL = 0x00, 0x14

fd = os.open("/dev/mem", os.O_RDWR | os.O_SYNC)
m = mmap.mmap(fd, 0x4000, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE, offset=AFI_BASE)


def rd(off):
    return struct.unpack("<I", m[off:off + 4])[0]


def wr(off, val):
    m[off:off + 4] = struct.pack("<I", val)


for n in range(4):
    r, w = rd(n * 0x1000 + RDCHAN_CTRL), rd(n * 0x1000 + WRCHAN_CTRL)
    print(f"HP{n}: RDCHAN_CTRL 0x{r:08X} ({32 if r & 1 else 64}-bit)  "
          f"WRCHAN_CTRL 0x{w:08X} ({32 if w & 1 else 64}-bit)")

if "--fix" in sys.argv:
    for off in (RDCHAN_CTRL, WRCHAN_CTRL):
        wr(off, rd(off) & ~1)
    print("HP0 set to 64-bit:", hex(rd(RDCHAN_CTRL)), hex(rd(WRCHAN_CTRL)))
