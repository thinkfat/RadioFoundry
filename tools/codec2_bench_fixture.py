#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Generate the private build header for a raw Codec 2 3200 speech fixture."""
import sys
from pathlib import Path

source, output = map(Path, sys.argv[1:])
data = source.read_bytes()
if not data or len(data) % 8 or len(data) > 104 * 8:
    sys.exit("Codec 2 bench fixture needs 1 to 104 complete eight-byte frames")

lines = ["static const uint8_t fixture[][CODEC2_3200_BYTES] = {"]
for offset in range(0, len(data), 8):
    lines.append("\t{ " + ", ".join(f"0x{byte:02x}" for byte in data[offset:offset + 8]) + " },")
lines.append("};")
output.write_text("\n".join(lines) + "\n")
