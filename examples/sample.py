"""Write a synthetic, MSB-aligned XYZ12 frame for the 25 fps example."""
import argparse
from array import array
from pathlib import Path
import struct
import sys


def header(w, h):
    # Classic little-endian TIFF. One uncompressed, interleaved strip.
    p = struct.pack
    offset = 8 + 2 + 10 * 12 + 4
    first_pixel = offset + 6
    fields = [
        (256, 4, 1, w), (257, 4, 1, h), (258, 3, 3, offset),
        (259, 3, 1, 1), (262, 3, 1, 2), (273, 4, 1, first_pixel),
        (277, 3, 1, 3), (278, 4, 1, h), (279, 4, 1, w*h*6), (284, 3, 1, 1),
    ]
    return (p('<2sHIH', b'II', 42, 8, len(fields)) +
            b''.join(p('<HHII', *field) for field in fields) +
            p('<I3H', 0, 16, 16, 16))


def make(target):
    w, h = 1998, 1080
    # Equal test codes exercise component zero. This is a coding pattern,
    # not a reference white or a display calibration chart.
    with target.open('xb') as stream:
        stream.write(header(w, h))
        for y in range(h):
            row = array('H')
            for x in range(w):
                radius = (2*x-w)**2 + (2*y-h)**2
                level = 512 + 3071*x//(w-1)
                if radius < 800**2:
                    level = 3456 if (radius//4096) % 2 else 640
                elif 48 <= y < 144 or h-144 <= y < h-48:
                    level = 512 + 2560*((x//(1 + x//128) + y//4) & 1)
                if min(x, w-1-x, y, h-1-y) < 24:
                    level = 0
                row.extend([level << 4]*3)
            if sys.byteorder != 'little':
                row.byteswap()
            stream.write(row.tobytes())


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path, nargs='?', default=Path('sample.tif'))
    make(parser.parse_args().output)
