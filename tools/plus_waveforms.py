#!/usr/bin/env python3
"""Convert the E-Ink 4 Plus vendor waveform tables (GC16, GL16, DU) into kiban's C data file.

The vendor headers are read as data only: every byte keeps its value and position
(layout [phase][to][from / 4], 2 bits per `from`, `from` 0 in bits 7..6). Only identifiers and
formatting are ours. See docs/design/004 §0 and docs/research/006 "Decision".

Usage (vendor checkout = CloudZao/Metalio-E-INK4-Plus at the pinned commit, read-only):
    python3 tools/plus_waveforms.py generate [--vendor DIR] [--out FILE]
    python3 tools/plus_waveforms.py check    [--vendor DIR] [--out FILE] [--mindreset DIR]

`check` re-generates in memory and requires the committed file to be identical, re-parses the
committed arrays and compares them byte for byte with the vendor headers, and (optionally) with
MindReset's tables (`--mindreset` = a directory holding gc16.h, gl16.h, du.h from
components/e0470_epaper_waveform/waveforms/ at the pinned commit).
"""
import argparse
import re
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_VENDOR = ROOT / "vendor/metalio-plus/main/boards/common/display/epdiy/waveforms"
DEFAULT_OUT = ROOT / "components/kiban/src/panel/plus_waveforms.c"

VENDOR_REPO = "https://github.com/CloudZao/Metalio-E-INK4-Plus"
VENDOR_COMMIT = "2742932"
VENDOR_DIR_IN_REPO = "main/boards/common/display/epdiy/waveforms"
MINDRESET_REPO = "https://github.com/MindReset/read_pico_firmware"
MINDRESET_COMMIT = "6a247cc94420b85c650b32a6b2c063a360070eee"

# (our name, vendor file, MindReset file, declared phases, initialised rows in the vendor file)
TABLES = [
    ("gc16", "my_waveform_gc.h", "gc16.h", 48, 47),
    ("gl16", "my_waveform_gl.h", "gl16.h", 48, 48),
    ("du", "my_waveform_du.h", "du.h", 20, 20),
]

VENDOR_MIT = """\
MIT License

Copyright (c) 2025 Shenzhen Xinzhi Future Technology Co., Ltd.
Copyright (c) 2025 Project Contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE."""

MINDRESET_APACHE = """\
Apache License
Version 2.0, January 2004
http://www.apache.org/licenses/

Copyright 2026 mindreset

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License."""


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


def parse_initializer(text):
    """Return (declared dims, nested lists) of the first `uint8_t name[a][b][c] = { ... };`."""
    text = strip_comments(text)
    m = re.search(r"uint8_t\s+\w+\s*((?:\[\s*\w+\s*\])+)\s*=\s*\{", text)
    if not m:
        raise ValueError("no uint8_t array initialiser found")
    dims = re.findall(r"\[\s*(\w+)\s*\]", m.group(1))
    pos = m.end() - 1
    tokens = re.finditer(r"\{|\}|0[xX][0-9a-fA-F]+|\d+|,|\S", text[pos:])
    stack, root = [], None
    for t in tokens:
        s = t.group(0)
        if s == "{":
            node = []
            if stack:
                stack[-1].append(node)
            stack.append(node)
        elif s == "}":
            root = stack.pop()
            if not stack:
                break
        elif s == ",":
            continue
        elif re.fullmatch(r"0[xX][0-9a-fA-F]+|\d+", s):
            stack[-1].append(int(s, 0))
        else:
            raise ValueError(f"unexpected token {s!r} in initialiser")
    return dims, root


def table_bytes(rows, phases):
    """Flatten [rows][16][4] into phases * 64 bytes; rows beyond the initialised ones are zero (C rules)."""
    if len(rows) > phases:
        raise ValueError(f"{len(rows)} rows > {phases} phases")
    out = bytearray()
    for r, row in enumerate(rows):
        if len(row) != 16 or any(len(e) != 4 for e in row):
            raise ValueError(f"row {r}: shape is not [16][4]")
        for e in row:
            for b in e:
                if not 0 <= b <= 0xFF:
                    raise ValueError(f"row {r}: value {b} out of range")
                out.append(b)
    out += bytes(64 * (phases - len(rows)))
    return bytes(out)


def load_vendor(vendor_dir):
    tables = {}
    for name, vfile, _mfile, phases, rows in TABLES:
        dims, data = parse_initializer((vendor_dir / vfile).read_text(encoding="utf-8"))
        if dims != [str(phases), "16", "4"]:
            raise ValueError(f"{vfile}: declared dims {dims}, expected [{phases}][16][4]")
        if len(data) != rows:
            raise ValueError(f"{vfile}: {len(data)} initialised rows, expected {rows}")
        tables[name] = table_bytes(data, phases)
    return tables


def comment_block(text, indent=" * "):
    return "\n".join((indent + line).rstrip() for line in text.splitlines())


def generate(tables):
    out = []
    out.append(f"""\
// E-Ink 4 Plus (E0470A14-AF) waveform tables: GC16, GL16, DU. DATA ONLY, generated by
// tools/plus_waveforms.py; do not edit by hand (the host test checks a CRC-32 per table).
/*
 * Origin
 *   {VENDOR_REPO} @ {VENDOR_COMMIT}
 *     {VENDOR_DIR_IN_REPO}/my_waveform_gc.h  (GC16, declared [48][16][4], 47 rows initialised)
 *     {VENDOR_DIR_IN_REPO}/my_waveform_gl.h  (GL16, [48][16][4])
 *     {VENDOR_DIR_IN_REPO}/my_waveform_du.h  (DU,   [20][16][4])
 *   The same bytes are published under Apache-2.0 by
 *   {MINDRESET_REPO} @ {MINDRESET_COMMIT}
 *     components/e0470_epaper_waveform/waveforms/{{gc16,gl16,du}}.h
 *   Both publishers label the tables "EPD Waveform Engineering Studio V2". Provenance: docs/research/006.
 *
 * Changes made by kiban: values and byte order are unchanged; the arrays are flattened to
 * [phase * 64 + to * 4 + from / 4] under our own identifiers; GC16's 48th phase, zero by C rules
 * in the vendor file, is written out as zeros.
 *
 * Byte layout: 2-bit drive code for (from, to) at bits (7 - 2 * (from % 4)) .. (6 - 2 * (from % 4));
 * codes 01 = toward black, 10 = toward white, 00 = no drive; level 0 = black, 15 = white.
 *
 * Notice of the vendor repository (MIT):
 *
{comment_block(VENDOR_MIT, " *   ")}
 *
 * Notice of the MindReset component (components/e0470_epaper_waveform/LICENSE; the same text is
 * {VENDOR_DIR_IN_REPO}/LICENSE.gray8 in the vendor repository):
 *
{comment_block(MINDRESET_APACHE, " *   ")}
 *
 * The full Apache-2.0 text and both notices are in THIRD_PARTY_NOTICES at the repository root.
 */
#include "plus_waveforms.h"
""")
    for name, _vfile, _mfile, phases, _rows in TABLES:
        data = tables[name]
        crc = zlib.crc32(data) & 0xFFFFFFFF
        out.append(f"\nstatic const uint8_t {name}_codes[{phases} * 64] = {{")
        for p in range(phases):
            for q in range(4):          # 4 lines per phase, each = 4 targets x 4 bytes
                chunk = data[p * 64 + q * 16: p * 64 + q * 16 + 16]
                hexes = ",".join(f"0x{b:02X}" for b in chunk)
                tag = f"  // phase {p + 1:2d}, to {q * 4:2d}-{q * 4 + 3:2d}"
                out.append(f"    {hexes},{tag}")
        out.append("};")
        out.append(
            f"const plus_wf_t plus_wf_{name} = "
            f"{{.name = \"{name.upper()}\", .phases = {phases}, .codes = {name}_codes, .crc32 = 0x{crc:08X}u}};"
        )
    return "\n".join(out) + "\n"


def parse_ours(text):
    tables = {}
    for name, _vfile, _mfile, phases, _rows in TABLES:
        m = re.search(rf"{name}_codes\[{phases} \* 64\] = \{{(.*?)\n\}};", text, flags=re.S)
        if not m:
            raise ValueError(f"{name}_codes not found in the committed file")
        body = strip_comments(m.group(1))
        vals = [int(v, 16) for v in re.findall(r"0x([0-9A-F]{2})", body)]
        if len(vals) != phases * 64:
            raise ValueError(f"{name}: {len(vals)} bytes, expected {phases * 64}")
        tables[name] = bytes(vals)
    return tables


def load_mindreset(mr_dir):
    tables = {}
    for name, _vfile, mfile, phases, _rows in TABLES:
        _dims, data = parse_initializer((mr_dir / mfile).read_text(encoding="utf-8"))
        tables[name] = table_bytes(data, phases)
    return tables


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=["generate", "check"])
    ap.add_argument("--vendor", type=Path, default=DEFAULT_VENDOR)
    ap.add_argument("--out", type=Path, default=DEFAULT_OUT)
    ap.add_argument("--mindreset", type=Path)
    a = ap.parse_args()

    vendor = load_vendor(a.vendor)
    text = generate(vendor)
    if a.cmd == "generate":
        a.out.write_text(text, encoding="utf-8")
        print(f"wrote {a.out.name}")
    else:
        committed = a.out.read_text(encoding="utf-8")
        if committed != text:
            sys.exit("FAIL: committed file differs from a fresh conversion")
        ours = parse_ours(committed)
        for name in vendor:
            if ours[name] != vendor[name]:
                sys.exit(f"FAIL: {name} bytes differ from the vendor table")
        print("committed file == fresh conversion; bytes == vendor tables")
        # The notices quoted in the generated file must match the licence files verbatim.
        repo_root = a.vendor.resolve().parents[5]
        for label, path, want in [("vendor LICENSE", repo_root / "LICENSE", VENDOR_MIT),
                                  ("LICENSE.gray8", a.vendor / "LICENSE.gray8", MINDRESET_APACHE)]:
            got = path.read_text(encoding="utf-8").strip()
            if got != want:
                sys.exit(f"FAIL: quoted notice differs from {label}")
            print(f"notice == {label}")
        if a.mindreset:
            mr = load_mindreset(a.mindreset)
            for name in vendor:
                print(f"{name}: MindReset {'identical' if mr[name] == vendor[name] else 'DIFFERENT'}")
    for name, _vfile, _mfile, phases, _rows in TABLES:
        print(f"{name}: {phases} phases, {len(vendor[name])} bytes, crc32 0x{zlib.crc32(vendor[name]) & 0xFFFFFFFF:08X}")


if __name__ == "__main__":
    main()
