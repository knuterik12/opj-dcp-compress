"""Cross-platform checks for the command-line release. No external test packages."""
from array import array
import argparse
from hashlib import sha256
import json
from pathlib import Path
import random
import subprocess
import sys
import tempfile

from examples import check_frame, sample


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('encoder', type=Path)
    parser.add_argument('--report', type=Path)
    args = parser.parse_args()
    tool = args.encoder.resolve(strict=True)
    records = {}

    def execute(*argv, success=True):
        result = subprocess.run([tool, *argv], stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, timeout=180)
        if result.returncode not in ([0] if success else [1, 2]):
            raise RuntimeError((argv, result.returncode, result.stderr[-2048:]))
        return result.stdout.decode().strip()

    def examine(name, frame, rate, cap, profile):
        data = frame.read_bytes()
        rsiz, counts = check_frame.inspect(data)
        require(rsiz == profile, name + ': wrong profile')
        check_frame.check(frame, rate, cap)
        records[name] = dict(sha256=sha256(data).hexdigest(), bytes=len(data),
                             tile_parts=counts, fps=rate, ceiling=cap, rsiz=rsiz)
        return data

    with tempfile.TemporaryDirectory(prefix='J2C test ') as folder:
        d = Path(folder)
        version = execute('--version')
        require('0.1.0' in version and '2.5.4' in version, version)
        require({'xyz12', 'qstep', 'deterministic', 'threads'}.issubset(
            execute('--capabilities').splitlines()), 'features missing')
        tif = d / 'sample.tif'
        sample.make(tif)
        source = tif.read_bytes()
        infile = d / 'flat.xyz'
        infile.write_bytes(source[len(sample.header(1998, 1080)):])
        for name, options in [
            ('example', ['-b', '240', '--qstep', '0.00390625']),
            ('default', []),
            ('fine', ['--qstep', '0.001953125']),
            ('threads', ['--threads', '4']),
        ]:
            target = d / (name + '.j2c')
            execute('-i', tif, '-o', target, '-r', '25', *options)
            examine(name, target, 25, 240, 3)
        example = d / 'example.j2c'
        original = example.read_bytes()
        require(records['example'] == records['default'] == records['threads'],
                'default or thread count changed the output')
        require(records['fine'] != records['default'], 'Qstep did not change the output')
        execute('-i', tif, '-o', example, '-r', '25', '-b', '185', success=False)
        require(example.read_bytes() == original, 'existing file overwritten')
        require(tif.read_bytes() == source, 'input changed')
        invalid = d / 'invalid.j2c'
        for flags in [['-b', '251'], ['--qstep', 'nan'], ['-r', '0'], ['-4k'],
                      ['-q', '50', '--qstep', '0.00390625']]:
            execute('-i', tif, '-o', invalid, *flags, success=False)
            require(not invalid.exists(), 'bad parameters left a file')
        for bad in [original[:-2], original[:100]+original[-2:]]:
            try:
                check_frame.inspect(bad)
            except ValueError:
                continue
            raise RuntimeError('accepted truncated frame')

        def raw(name, width, height, rate, cap, source_file, good, *more):
            out = d / name
            out.mkdir()
            execute('--raw', '-i', source_file, '-d', out, '-W', str(width), '-H', str(height),
                    '-c', 'xyz12', '-r', str(rate), '-b', str(cap), *more, success=good)
            files = list(out.iterdir())
            if not good:
                require(not files, name + ': incomplete input left output')
                return
            require(files == [out/'f000001.j2c'], 'unexpected frames or temporary files')
            return examine(name, files[0], rate, cap, 4 if '-4k' in more else 3)

        require(raw('raw', 1998, 1080, 25, 240, infile, True) == original,
                'MSB-aligned XYZ12 differs between input paths')
        with infile.open('r+b') as stream:
            stream.truncate(infile.stat().st_size - 1)
        raw('short', 1998, 1080, 25, 240, infile, False)
        # One component carries almost all the detail. Test near both ceilings.
        noise = d / 'detail.xyz'
        rng = random.Random(20261224)
        with noise.open('wb') as stream:
            for _ in range(1080):
                row = array('H')
                for i in range(1998):
                    row.extend([rng.getrandbits(12) << 4] * 3)
                if sys.byteorder != 'little':
                    row.byteswap()
                stream.write(row.tobytes())
        for cap in (240, 250):
            raw('detail' + str(cap), 1998, 1080, 25, cap, noise, True)
        with noise.open('wb') as stream:
            for _ in range(1716):
                stream.write(b'\x00' * (4096 * 6))
        raw('scope4k', 4096, 1716, 24, 240, noise, True, '-4k')
        require(not list(d.glob('.*.tmp')), 'staging files left behind')
        print('Encoder and byte checks passed', flush=True)
        if args.report:
            with args.report.open('x') as out:
                json.dump(dict(version=version, cases=records), out, indent=2, sort_keys=True)


if __name__ == '__main__':
    main()
