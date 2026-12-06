#!/usr/bin/env python3
"""Compare two E-Ink 4 Plus bootloader images, ignoring what changes with every build (kiban design/006 §9):
esp_bootloader_desc.date_time (24 bytes; the desc follows the image header and the first segment header, at 0x20),
the checksum byte (last byte before the appended SHA-256) and the appended SHA-256 (last 32 bytes).
usage: compare.py A.bin B.bin   -> exit 0 when equal under the mask"""
import sys

DESC = 0x20            # 24-byte image header + 8-byte segment header
DATE = DESC + 4 + 4 + 32
DATE_LEN = 24


def masked(path):
    d = bytearray(open(path, 'rb').read())
    if d[0] != 0xE9 or d[DESC] != 0x50:
        sys.exit(f'{path}: not a bootloader image with an esp_bootloader_desc at 0x{DESC:x}')
    d[DATE:DATE + DATE_LEN] = bytes(DATE_LEN)
    d[-33] = 0
    d[-32:] = bytes(32)
    return d


a, b = masked(sys.argv[1]), masked(sys.argv[2])
if len(a) != len(b):
    sys.exit(f'sizes differ: {len(a)} vs {len(b)}')
diff = [i for i in range(len(a)) if a[i] != b[i]]
if diff:
    print(f'{len(diff)} bytes differ, first at 0x{diff[0]:x}')
    sys.exit(1)
print(f'equal under the mask ({len(a)} B; date_time 0x{DATE:x}+{DATE_LEN}, checksum, SHA-256 ignored)')
