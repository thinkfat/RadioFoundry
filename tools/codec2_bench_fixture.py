#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Generate a private build header for a Codec 2 bench fixture."""
import argparse
import struct
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--pcm", action="store_true", help="signed 16-bit little-endian PCM at 8 kHz")
parser.add_argument("source", type=Path)
parser.add_argument("output", type=Path)
args = parser.parse_args()
data = args.source.read_bytes()
frame_bytes = 320 if args.pcm else 8
if not data or len(data) % frame_bytes or len(data) > 104 * frame_bytes:
    parser.error(f"fixture needs 1 to 104 complete {frame_bytes}-byte frames")

if args.pcm:
    lines = ["static const int16_t pcm_fixture[][CODEC2_3200_SAMPLES] = {"]
    for samples in struct.iter_unpack("<160h", data):
        lines.append("\t{")
        for i in range(0, len(samples), 16):
            lines.append("\t\t" + ", ".join(map(str, samples[i:i + 16])) + ",")
        lines.append("\t},")
else:
    lines = ["static const uint8_t fixture[][CODEC2_3200_BYTES] = {"]
    for offset in range(0, len(data), frame_bytes):
        lines.append("\t{ " + ", ".join(f"0x{byte:02x}" for byte in data[offset:offset + frame_bytes]) + " },")
lines.append("};")
args.output.write_text("\n".join(lines) + "\n")
