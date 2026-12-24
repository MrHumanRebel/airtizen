#!/usr/bin/env python3
"""Fix FFmpeg 7.1.5's DTS encoder table in a built libavcodec.a, in place.

channel_reorder_lfe[9] (dcaenc.h, 5.1) ends at the last main channel, so the
encoder keeps the right rear's samples as the LFE filter's history: the right
rear leaks into the subwoofer and the LFE itself is damaged. The missing entry
is the LFE's own index, 3. Done here, not in the FFmpeg build scripts, so the
cached dependency builds stay valid. Safe to run again.
"""
import sys
from pathlib import Path

def rows(entry):
    table = ([0, 1, 3, 4, -1, -1, -1, -1, -1], [2, 0, 1, 4, 5, entry, -1, -1, -1], [3, 4, 0, 1, 5, 6, -1, -1, -1])
    return bytes(v & 255 for row in table for v in row)

path = Path(sys.argv[1])
data = path.read_bytes()
if rows(-1) in data:
    path.write_bytes(data.replace(rows(-1), rows(3)))
elif rows(3) not in data:
    sys.exit(f'{path}: DTS channel table not found; check dcaenc.h of this FFmpeg version')
