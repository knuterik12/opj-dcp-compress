# opj-dcp-compress

Encode a 2K or 4K frame as a cinema JPEG 2000 codestream on your own computer.
Use the command line to convert an XYZ TIFF or a stream of uncompressed frames
to individual `.j2c` files. MXF wrapping, audio and DCP assembly are separate steps.

[Download a release](https://github.com/knuterik12/opj-dcp-compress/releases)
or [read about component size limits](https://www.knuterikevensen.com/2026/12/18/davinci-resolve-kakadu-dcp-bitrate-automatic/).
The first release is 0.1.0. It uses OpenJPEG 2.5.4 with a patch for direct
control of the quantization step. The command checks each encoded frame
before saving it.

## Encode the sample

Extract the archive into a writable folder. On Mac, copy the folder out of
the disk image first. Open a terminal there. The packages include sample.tif.
For a source build, run python3 examples/sample.py to generate it.

On macOS and Linux run

    ./opj-dcp-compress -i sample.tif -o sample.j2c -r 25 -b 240 --qstep 0.00390625
    python3 examples/check_frame.py sample.j2c

On Windows open PowerShell and run

    .\opj-dcp-compress.exe -i sample.tif -o sample.j2c -r 25 -b 240 --qstep 0.00390625
    py -3 examples/check_frame.py sample.j2c

Python is optional for the binary. The example checker needs Python 3.9 or later.
Alternatively, open [J2K Coding Check](https://tools.dcpformat.net/j2k-check/)
and drop in sample.j2c to inspect its coding parameters. This example tests
codestream byte counts. Validate the entire finished package separately.

At 25 fps the chosen 240 Mbit/s ceiling allows 1,200,000 bytes for a whole
frame. The 200 Mbit/s component ceiling allows 1,000,000 bytes per 2K component.
The checker walks the tile-parts by their Psot lengths. Each includes the 12
bytes of SOT and two bytes of SOD. For the encoder’s six-part 4K layout the
first three are the 2K base portions. The full frame limit still covers all
six plus the main header and end marker.

## Choose a setting

* Start with 1/256 (0.00390625) under 240 Mbit/s. These are the defaults.
  Choose the actual frame rate with -r. The default is 24.
* For grain or fine detail try 1/512 (0.001953125) with a different output
  name and compare the decoded pictures, including transitions into black.
  A smaller step can retain more detail and use more space. The size ceiling
  can still limit detail. Neither setting guarantees pixel-perfect black at
  an edge or a particular file size.
* The bitrate is a ceiling. Frame sizes vary. The patch controls quantization.
  The command measures whole frames and components after encoding, retries
  when a limit is exceeded and refuses a frame that still cannot fit.
* Use -4k for a 4K picture, for example 3996 × 2160 or 4096 × 1716.
  Choose the raster and rate for your delivery. The example checks above
  assume ordinary 2D cinema delivery. Supply --fps and --mbps to the Python
  checker for a different rate or integer ceiling.

## Use your own pictures

TIFF input is one uncompressed, strip-based, three-channel unsigned 16-bit
image containing interleaved X′Y′Z′ codes, each 12-bit value shifted left by
four bits. Ordinary RGB TIFFs would produce the wrong colours. The example
uses equal code values to concentrate detail in one component. It is a test
of coding. Do not use it as a calibration reference.

For a file of consecutive 1998 × 1080 frames of the same XYZ12 data, packed
little-endian without padding or a header, run

    mkdir frames
    ./opj-dcp-compress --raw -i picture.xyz -d frames -W 1998 -H 1080 -c xyz12 -r 25 -b 240 --qstep 0.00390625 --threads 4

The result starts with frames/f000001.j2c. A single dash for the input
reads standard input. For full-range 16-bit RGB, choose the source colour
preset, for example -c rec709-24 for Rec. 709 primaries and gamma 2.4.
Use --help to list the presets. The xyz preset takes full-range 16-bit
X′Y′Z′. Use xyz12 for already aligned 12-bit codes.

Use trusted source files and a new, empty folder per run. Existing outputs
are refused. If the command returns a nonzero status, stop. Earlier complete
frames can remain after a failure. Check the source and frame count before
wrapping. When using a pipe, also check the exit code of the source process.

## Build from source

Use Python 3.12 or later, Git, CMake 3.20 or later and either Clang on Linux,
Apple Clang on macOS, or Visual Studio 2022 with the x64 C++ tools on Windows.
Run these commands from a new checkout.

    python3 build.py
    python3 test_encoder.py build/out/bin/opj-dcp-compress

On Windows use py -3 in place of python3 and add .exe to the test path.
The build script downloads two pinned source archives, checks SHA-256,
applies openjpeg-qstep.patch and builds static libraries in a fresh directory.
To build offline pass --archives DIR with openjpeg-2.5.4.tar.gz and
tiff-4.7.2.tar.gz in that directory. Use --build DIR to select a new build
directory. The tests generate their own inputs, including a high-detail
25 fps test, and check both byte ceilings, 4K layout and output handling.

[Licence](LICENSE) · [Third-party notices](NOTICE.md)
