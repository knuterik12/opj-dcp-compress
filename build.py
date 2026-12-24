"""Build the command and its two pinned static libraries in a fresh directory."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import urllib.request

ROOT = Path(__file__).resolve().parent
SOURCES = {
    'openjpeg-2.5.4': (
        'https://codeload.github.com/uclouvain/openjpeg/tar.gz/refs/tags/v2.5.4',
        'a695fbe19c0165f295a8531b1e4e855cd94d0875d2f88ec4b61080677e27188a'),
    'tiff-4.7.2': (
        'https://download.osgeo.org/libtiff/tiff-4.7.2.tar.gz',
        '672bd7d10aee4606171afb864f3570b83340f6a33e2c186dc0512f7145ffdf6a'),
}
WINDOWS = sys.platform == 'win32'


def unpack(name, directory, archives):
    url, expected = SOURCES[name]
    if archives:
        archive = archives / (name + '.tar.gz')
    else:
        archive = directory / (name + '.tar.gz')
        with urllib.request.urlopen(url, timeout=90) as src, archive.open('xb') as dst:
            shutil.copyfileobj(src, dst)
    with archive.open('rb') as stream:
        if hashlib.file_digest(stream, 'sha256').hexdigest() != expected:
            raise SystemExit('Incorrect SHA-256 for ' + str(archive))
        stream.seek(0)
        with tarfile.open(fileobj=stream, mode='r:gz') as package:
            package.extractall(directory, filter='data')
    return directory / name


def run(*args, cwd=None):
    subprocess.run(args, cwd=cwd, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, default=ROOT / 'build')
    parser.add_argument('--archives', type=Path, help='Use previously downloaded source archives')
    parser.add_argument('--jobs', type=int, default=4)
    args = parser.parse_args()
    base = args.build.resolve()
    base.mkdir(parents=True)
    prefix = base / 'out'
    cfg = ['-DCMAKE_BUILD_TYPE=Release', '-DBUILD_SHARED_LIBS=OFF',
           '-DCMAKE_INSTALL_LIBDIR=lib', '-DCMAKE_INSTALL_PREFIX=' + prefix.as_posix(),
           '-DCMAKE_POLICY_VERSION_MINIMUM=3.10']
    if WINDOWS:
        cfg += ['-G', 'Visual Studio 17 2022', '-A', 'x64',
                '-DCMAKE_POLICY_DEFAULT_CMP0091=NEW',
                '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded']
    else:
        cfg += ['-DCMAKE_C_COMPILER=clang', '-DCMAKE_CXX_COMPILER=clang++']

    def build(src, name, options):
        dest = base / name
        run('cmake', '-S', src, '-B', dest, *cfg, *options)
        run('cmake', '--build', dest, '--config', 'Release', '--parallel', str(args.jobs))
        run('cmake', '--install', dest, '--config', 'Release')

    opj = unpack('openjpeg-2.5.4', base, args.archives)
    tiff = unpack('tiff-4.7.2', base, args.archives)
    subprocess.run(['git', '-c', 'core.autocrlf=false', 'apply', '--whitespace=nowarn', ROOT / 'openjpeg-qstep.patch'],
                   cwd=opj, check=True, env=dict(os.environ, GIT_CEILING_DIRECTORIES=str(base)))
    # Pin all five patched files too. This also catches git apply silently
    # skipping paths in a subdirectory of an enclosing working tree.
    for filename, digest in PATCHED.items():
        path = opj / 'src/lib/openjp2' / filename
        if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise SystemExit('OpenJPEG patch verification failed for ' + filename)
    flags = ['/fp:precise'] if WINDOWS else [
        '-ffp-contract=off', '-fno-fast-math', '-U__SSE__', '-U__SSE2__',
        '-U__SSE3__', '-U__SSSE3__', '-U__SSE4_1__', '-U__SSE4_2__',
        '-U__AVX__', '-U__AVX2__', '-U__AVX512F__']
    build(opj, 'opj', ['-DBUILD_STATIC_LIBS=ON', '-DBUILD_DOC=OFF',
                       '-DBUILD_CODEC=OFF', '-DBUILD_TESTING=OFF',
                       '-DOPJ_USE_THREAD=ON', '-DCMAKE_C_FLAGS=' + ' '.join(flags)])
    # Uncompressed TIFF needs no external compression libraries.
    disabled = ['tiff-tools', 'tiff-tests', 'tiff-contrib', 'tiff-docs', 'tiff-deprecated',
                'tiff-cxx', 'tiff-framework', 'tiff-opengl', 'zlib', 'libdeflate', 'jpeg', 'old-jpeg', 'jbig', 'lerc',
                'lzma', 'webp', 'zstd', 'pixarlog', 'jpeg12']
    # Keep compiler-local paths out of LibTIFF's __FILE__ diagnostic strings.
    directory_code = tiff / 'libtiff/tif_dir.c'
    directory_code.write_bytes(b'#line 1 "tif_dir.c"\n' + directory_code.read_bytes())
    build(tiff, 'tiff', ['-D' + name + '=OFF' for name in disabled])
    build(ROOT, 'program', ['-DDEPS=' + prefix.as_posix()])
    tool = prefix / 'bin' / ('opj-dcp-compress.exe' if WINDOWS else 'opj-dcp-compress')
    run(tool, '--version')
    caps = subprocess.check_output([tool, '--capabilities'], text=True).splitlines()
    if not {'qstep', 'deterministic', 'threads', 'xyz12'}.issubset(caps):
        raise SystemExit('Unexpected encoder capabilities')
    print(tool)


PATCHED = {'dwt.c': '5846f181535b7c0a586c8cebd95697fc0fb3393b12f188639820854821f2ea13',
 'dwt.h': '96a0780f0e0613ed0dfd0dd877ff6f70012aa81f4416d741b70257b9e4e08ced',
 'j2k.c': 'd95c5327a2d0552e65bbfd130515d4e4e16e0f4eaca560a9d847174bb5502962',
 'j2k.h': '05e121889c395a320508c2396befae797e36b4327ed9b3ff6fe1f1db8693fffc',
 'openjpeg.h': '1850054be4e4a9644f4a8e6c530e054aeb1847cf431dca8c1c5b7bcee36266cf'}

if __name__ == '__main__':
    main()
