#!/usr/bin/env python3
"""Check a simulator orbit capture pixel for pixel.

    SIM_ORBIT_MS=300 SIM_ORBITSHOT=/tmp/orbit/shot .pio/build/native/program
    python3 tests/orbit_shots_check.py /tmp/orbit/shot

For every orbit position NN the simulator saved two 466x466 pictures: shot-NN.bmp, what the
glass showed, and shot-NN-frame.bmp, the same frame unmoved. This checks that the first is
exactly the second moved by that position's offset, with black in the strip the move
uncovered. The offsets are read from src/burnin_orbit.h, so this cannot drift from the walk.
Exit status 0 when every position matches.
"""
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def walk():
    src = open(os.path.join(HERE, '..', 'src', 'burnin_orbit.h')).read()
    block = re.search(r'kWalk\[\]\s*=\s*\{(.*?)\};', src, re.S).group(1)
    return [(int(x), int(y)) for x, y in re.findall(r'\{\s*(-?\d+),\s*(-?\d+)\s*\}', block)]


def load(path):
    b = open(path, 'rb').read()
    off = struct.unpack_from('<I', b, 10)[0]
    w, h = struct.unpack_from('<ii', b, 18)
    if struct.unpack_from('<H', b, 28)[0] != 32:
        sys.exit(f'{path}: expected a 32-bit BMP')
    top_down = h < 0
    h = abs(h)
    rows = []
    for y in range(h):
        r = y if top_down else h - 1 - y
        rows.append([v & 0xFFFFFF for v in struct.unpack_from(f'<{w}I', b, off + r * w * 4)])
    return w, h, rows


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    prefix = sys.argv[1]
    failures = 0
    for i, (ox, oy) in enumerate(walk(), start=1):
        glass_path, frame_path = f'{prefix}-{i:02d}.bmp', f'{prefix}-{i:02d}-frame.bmp'
        if not (os.path.exists(glass_path) and os.path.exists(frame_path)):
            print(f'{i:02d} missing {glass_path} or {frame_path}')
            failures += 1
            continue
        w, h, glass = load(glass_path)
        _, _, frame = load(frame_path)
        bad = 0
        for y in range(h):
            for x in range(w):
                sx, sy = x - ox, y - oy
                want = frame[sy][sx] if (0 <= sx < w and 0 <= sy < h) else 0
                bad += glass[y][x] != want
        failures += bad != 0
        print(f'{i:02d} ({ox:+d},{oy:+d})  {"ok" if bad == 0 else f"FAIL: {bad} pixels differ"}')
    print('all positions match' if failures == 0 else f'{failures} position(s) failed')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
