"""Measure the whole codestream and component byte counts of this encoder's J2C files."""
import argparse
from pathlib import Path
import struct


def inspect(data):
    """Return Cinema Rsiz and tile-part lengths for our single-tile CPRL layout."""
    if not data.startswith(b'\xffO\xffQ') or not data.endswith(b'\xff\xd9'):
        raise ValueError('expected a complete raw J2C codestream')
    profile = int.from_bytes(data[6:8], 'big')
    if profile not in (3, 4):
        raise ValueError('expected a Cinema 2K or Cinema 4K profile')
    pos = 2
    stop = len(data) - 2
    cod = None
    while pos < stop and data[pos:pos+2] != b'\xff\x90':
        if pos + 4 > stop or data[pos] != 255:
            raise ValueError('incomplete main header')
        tag, size = struct.unpack_from('>HH', data, pos)
        if size < 2 or pos + size + 2 > stop:
            raise ValueError('bad main-header marker length')
        if tag == 0xff52:
            cod = data[pos+4:pos+size+2]
        pos += size + 2
    if not cod or cod[1:4] != b'\x04\x00\x01':
        raise ValueError('expected one layer with CPRL progression')
    parts = []
    expected = 3 if profile == 3 else 6
    while pos < stop:
        if pos + 14 > stop:
            raise ValueError('missing tile-part header')
        sot, size, tile, psot, number, total, sod = struct.unpack_from('>HHHIBBH', data, pos)
        if (sot, size, tile, number, sod) != (0xff90, 10, 0, len(parts), 0xff93):
            raise ValueError('unexpected tile-part order or format')
        if psot < 14 or total not in (0, expected) or pos + psot > stop:
            raise ValueError('invalid tile-part length or count')
        parts.append(psot)
        pos += psot
    if len(parts) != expected:
        raise ValueError('missing or extra tile-parts')
    return profile, parts


def check(path, fps, mbps):
    frame_limit = mbps * 1_000_000 // (8 * fps)
    component_limit = 200_000_000 // (8 * fps)
    with path.open('rb') as stream:
        data = stream.read(16 * 1024 * 1024 + 1)
    if len(data) > 16 * 1024 * 1024:
        raise ValueError('file exceeds the example reader limit')
    profile, parts = inspect(data)
    print(path, '2K' if profile == 3 else '4K', 'at', fps, 'fps')
    print(f'  Whole frame    {len(data):>10,} / {frame_limit:,} bytes')
    for index, count in enumerate(parts[:3]):
        print(f'  2K component {index} {count:>10,} / {component_limit:,} bytes')
    if len(data) > frame_limit or max(parts[:3]) > component_limit:
        raise ValueError('byte ceiling exceeded')
    print('  Both byte checks passed.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('frames', type=Path, nargs='+')
    parser.add_argument('--fps', type=int, default=25)
    parser.add_argument('--mbps', type=int, default=240)
    args = parser.parse_args()
    if args.fps <= 0 or not 1 <= args.mbps <= 250:
        parser.error('provide a positive frame rate and a ceiling of 1 to 250 Mbit/s')
    failures = 0
    for frame in args.frames:
        try:
            check(frame, args.fps, args.mbps)
        except (ValueError, OSError) as exc:
            print(frame, exc)
            failures += 1
    raise SystemExit(1 if failures else 0)
