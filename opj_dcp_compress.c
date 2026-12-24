/* opj-dcp-compress. Cinema JPEG 2000 encoding with OpenJPEG and QSTEP.
 * Copyright (c) 2026 Knut Erik Evensen. MIT licence, see LICENSE.
 * For the pinned build and input formats see README.md.
 */

#include <openjpeg-2.5/openjpeg.h>
#include <tiffio.h>

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "colour_transform.h"

#define MAX_ENCODER_THREADS 64

/* The raw-frame pipe protocol and its machine-readable evidence are
 * byte-exact: without _O_BINARY the Windows CRT translates 0x0A on text-mode
 * streams, corrupting frames and changing diagnostic line endings. No-op
 * elsewhere. */
static void binary_stdio(void)
{
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#endif
}

static void error_cb(const char *msg, void *unused)
{
    (void)unused;
    fprintf(stderr, "openjpeg error: %s", msg);
}

static void quiet_cb(const char *msg, void *unused)
{
    (void)msg;
    (void)unused;
}

static opj_image_t *read_tiff_xyz12(const char *path)
{
    TIFF *tif = TIFFOpen(path, "r");
    if (!tif) {
        fprintf(stderr, "cannot open TIFF %s\n", path);
        return NULL;
    }
    uint32_t w = 0, h = 0;
    uint16_t bps = 0, spp = 0;
    TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w);
    TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h);
    TIFFGetField(tif, TIFFTAG_BITSPERSAMPLE, &bps);
    TIFFGetField(tif, TIFFTAG_SAMPLESPERPIXEL, &spp);
    uint16_t compression = 0, format = 0;
    TIFFGetFieldDefaulted(tif, TIFFTAG_COMPRESSION, &compression);
    TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLEFORMAT, &format);
    if (!w || !h || w > 4096 || h > 2160 || TIFFIsTiled(tif) ||
        compression != COMPRESSION_NONE || format != SAMPLEFORMAT_UINT ||
        TIFFNumberOfDirectories(tif) != 1) {
        fprintf(stderr, "%s: expected one uncompressed unsigned strip image within 4096x2160\n", path);
        TIFFClose(tif);
        return NULL;
    }
    if (bps != 16 || spp != 3) {
        fprintf(stderr, "%s: need 16-bit 3-sample TIFF, got %u-bit %u-sample\n",
                path, bps, spp);
        TIFFClose(tif);
        return NULL;
    }
    /* The loop below reads three interleaved words per pixel from one
     * scanline. A separate-planar TIFF's scanline is one band (width x 2
     * bytes), so that loop would read past the buffer; any layout whose
     * row is not exactly width x 6 bytes is not the one this reads. */
    uint16_t layout = 0;
    TIFFGetFieldDefaulted(tif, TIFFTAG_PLANARCONFIG, &layout);
    if (layout != PLANARCONFIG_CONTIG
            || TIFFScanlineSize64(tif) != (uint64_t)w * 6) {
        fprintf(stderr, "%s: need interleaved 16-bit three-sample TIFF rows\n",
                path);
        TIFFClose(tif);
        return NULL;
    }

    opj_image_cmptparm_t cmpt[3];
    memset(cmpt, 0, sizeof(cmpt));
    for (int i = 0; i < 3; i++) {
        cmpt[i].dx = 1;
        cmpt[i].dy = 1;
        cmpt[i].w = w;
        cmpt[i].h = h;
        cmpt[i].prec = 12;
        cmpt[i].sgnd = 0;
    }
    opj_image_t *image = opj_image_create(3, cmpt, OPJ_CLRSPC_SRGB);
    if (!image) {
        TIFFClose(tif);
        return NULL;
    }
    image->x0 = 0;
    image->y0 = 0;
    image->x1 = w;
    image->y1 = h;

    tmsize_t scanline = TIFFScanlineSize(tif);
    uint16_t *row = _TIFFmalloc(scanline);
    if (!row) {
        opj_image_destroy(image);
        TIFFClose(tif);
        return NULL;
    }
    for (uint32_t y = 0; y < h; y++) {
        if (TIFFReadScanline(tif, row, y, 0) < 0) {
            fprintf(stderr, "%s: TIFF read failed at row %u\n", path, y);
            _TIFFfree(row);
            opj_image_destroy(image);
            TIFFClose(tif);
            return NULL;
        }
        for (uint32_t x = 0; x < w; x++) {
            /* 16-bit container back down to the 12-bit X'Y'Z' values */
            image->comps[0].data[y * w + x] = row[x * 3 + 0] >> 4;
            image->comps[1].data[y * w + x] = row[x * 3 + 1] >> 4;
            image->comps[2].data[y * w + x] = row[x * 3 + 2] >> 4;
        }
    }
    _TIFFfree(row);
    TIFFClose(tif);
    return image;
}

static opj_image_t *make_xyz12_image(uint32_t w, uint32_t h)
{
    opj_image_cmptparm_t cmpt[3];
    memset(cmpt, 0, sizeof(cmpt));
    for (int i = 0; i < 3; i++) {
        cmpt[i].dx = 1;
        cmpt[i].dy = 1;
        cmpt[i].w = w;
        cmpt[i].h = h;
        cmpt[i].prec = 12;
        cmpt[i].sgnd = 0;
    }
    opj_image_t *image = opj_image_create(3, cmpt, OPJ_CLRSPC_SRGB);
    if (image) {
        image->x0 = 0;
        image->y0 = 0;
        image->x1 = w;
        image->y1 = h;
    }
    return image;
}

/* struct gamut_limit, init_gamut_limit and print_gamut_stats live in
 * colour_transform.h, shared with dcp-colour-convert --forward. */

/* Test hook for pipeline parity: the post-transform, pre-encode X'Y'Z'
 * samples of one frame, as interleaved 16-bit words with the 12-bit code
 * MSB-aligned (<<4) -- the same layout ffmpeg's xyz12le rawvideo, the
 * XYZ TIFFs and dcp-colour-convert --forward all use. */
static int dump_xyz_frame(const char *dir, int frame, opj_image_t *image,
                          uint16_t *row, uint32_t w, uint32_t h)
{
    char path[4096];
    int n = snprintf(path, sizeof(path), "%s/f%06d.xyz", dir, frame + 1);
    if (n < 0 || (size_t)n >= sizeof(path)) {
        fprintf(stderr, "dump path is too long\n");
        return 0;
    }
    FILE *f = fopen(path, "wbx");
    if (!f) {
        fprintf(stderr, "cannot open dump output %s\n", path);
        return 0;
    }
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++)
            for (int c = 0; c < 3; c++)
                row[x * 3 + c] =
                    (uint16_t)(image->comps[c].data[y * w + x] << 4);
        if (fwrite(row, sizeof(uint16_t), (size_t)w * 3, f) != (size_t)w * 3) {
            fprintf(stderr, "dump write failed for %s\n", path);
            fclose(f);
            return 0;
        }
    }
    if (fclose(f) != 0) {
        fprintf(stderr, "dump close failed for %s\n", path);
        return 0;
    }
    return 1;
}

/* Return 1 for a complete frame, 0 for clean EOF, -1 for a partial/error. */
static int read_raw_frame(FILE *input, opj_image_t *image,
                          uint16_t *row, uint32_t w, uint32_t h,
                          const struct colour_preset *preset,
                          const double matrix[9],
                          struct gamut_limit *limit)
{
    for (uint32_t y = 0; y < h; y++) {
        /* Counted in bytes: in 16-bit units a single trailing byte reads as
         * zero samples, and a stream cut one byte into a frame would pass
         * for a clean end. */
        size_t got = fread(row, 1, (size_t)w * 3 * sizeof(uint16_t), input);
        if (got == 0 && y == 0 && feof(input))
            return 0;
        if (got != (size_t)w * 3 * sizeof(uint16_t)) {
            fprintf(stderr, "partial raw frame at row %u: got %zu of %u samples\n",
                    y, got / sizeof(uint16_t), w * 3);
            return -1;
        }
        for (uint32_t x = 0; x < w; x++) {
            if (preset->transfer == TRANSFER_XYZ) {
                /* Full-range 16-bit X'Y'Z' (e.g. an ffmpeg lut3d output)
                 * -> 12-bit DCDM codes, rounded, not truncated. */
                for (int c = 0; c < 3; c++)
                    image->comps[c].data[y * w + x] =
                        (int)(((uint32_t)row[x * 3 + c] * 4095u + 32767u) / 65535u);
            } else if (preset->transfer == TRANSFER_XYZ12) {
                /* MSB-aligned 12-bit in a 16-bit word: exactly what the TIFF
                 * reader above accepts, down to the same shift, so the same
                 * frame encodes to the same codestream through either lane.
                 * Anything in the low nibble is not this layout -- refuse it
                 * rather than truncate someone's full-range frame in silence. */
                for (int c = 0; c < 3; c++) {
                    uint16_t sample = row[x * 3 + c];
                    if (sample & 0xFu) {
                        fprintf(stderr,
                                "row %u sample %u (%u) is not MSB-aligned "
                                "12-bit; -c xyz12 needs xyz12le input, use "
                                "-c xyz for full-range 16-bit\n",
                                y, x * 3 + c, (unsigned)sample);
                        return -1;
                    }
                    image->comps[c].data[y * w + x] = sample >> 4;
                }
            } else if (limit != NULL) {
                int xyz[3];
                if (!convert_rgb_pixel_limited(&row[x * 3], preset, matrix,
                                               limit->to_rgb, limit->from_rgb,
                                               limit->mode, xyz, &limit->stats)) {
                    print_gamut_stats(limit);
                    fprintf(stderr,
                            "pixel outside the %s gamut rejected by error policy\n",
                            limit->target->name);
                    return -1;
                }
                image->comps[0].data[y * w + x] = xyz[0];
                image->comps[1].data[y * w + x] = xyz[1];
                image->comps[2].data[y * w + x] = xyz[2];
            } else {
                int xyz[3];
                convert_rgb_pixel(&row[x * 3], preset, matrix, xyz);
                image->comps[0].data[y * w + x] = xyz[0];
                image->comps[1].data[y * w + x] = xyz[1];
                image->comps[2].data[y * w + x] = xyz[2];
            }
        }
    }
    return 1;
}

/* Remove what an attempt of this run left at the output path. A
 * directory, device, FIFO or socket standing there was never this run's:
 * remove() would delete an empty directory, or a device node such as
 * /dev/null when run as root. Only a file or a symlink is removed, as
 * before. (Windows' remove() deletes neither a directory nor a device.) */
static void remove_own_output(const char *path)
{
#ifndef _WIN32
    struct stat info;
    if (lstat(path, &info) != 0
            || !(S_ISREG(info.st_mode) || S_ISLNK(info.st_mode)))
        return;
#endif
    remove(path);
}

static int parse_int_strict(const char *s, int *out_val)
{
    if (!s || !*s || isspace((unsigned char)*s))
        return 0;
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (errno == ERANGE || !end || *end != '\0' || v < INT_MIN || v > INT_MAX)
        return 0;
    *out_val = (int)v;
    return 1;
}

static int parse_u32_strict(const char *s, uint32_t *out_val)
{
    if (!s || !*s || isspace((unsigned char)*s) || *s == '-')
        return 0;
    errno = 0;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (errno == ERANGE || !end || *end != '\0' || v > UINT32_MAX)
        return 0;
    *out_val = (uint32_t)v;
    return 1;
}

static int parse_double_strict(const char *s, double *out_val)
{
    if (!s || !*s || isspace((unsigned char)*s))
        return 0;
    errno = 0;
    char *end = NULL;
    double v = strtod(s, &end);
    if (errno == ERANGE || !end || *end != '\0' || !isfinite(v))
        return 0;
    *out_val = v;
    return 1;
}

static int paths_equal_simple(const char *a, const char *b)
{
    if (!a || !b)
        return 0;
    if (!strcmp(a, b))
        return 1;
#ifndef _WIN32
    struct stat sa, sb;
    if (stat(a, &sa) == 0 && stat(b, &sb) == 0
            && sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino)
        return 1;
#endif
    return 0;
}

static int validate_cinema_geometry(uint32_t w, uint32_t h, int fourk)
{
    if (!w || !h || w > 4096 || h > 2160) {
        fprintf(stderr, "opj-dcp-compress: dimensions %ux%u exceed cinema bounds (max 4096x2160)\n", w, h);
        return 0;
    }
    int raster_is_4k = (w > 2048 || h > 1080);
    if (raster_is_4k && !fourk) {
        fprintf(stderr, "opj-dcp-compress: %ux%u requires -4k (refusing silent OPJ_PROFILE_NONE downgrade)\n", w, h);
        return 0;
    }
    if (!raster_is_4k && fourk) {
        fprintf(stderr, "opj-dcp-compress: -4k requires a 4K raster (>2048x1080), got %ux%u\n", w, h);
        return 0;
    }
    return 1;
}

static uint16_t read_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
         | ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

/* Verify emitted J2K codestream structure (SOC..EOC), expected Cinema Rsiz,
 * whole-codestream size, and the first three 2K tile-part Psot lengths
 * (which include the 14-byte SOT+SOD header counted by DCI §4.3.3).
 * Returns: 1 = compliant, 0 = valid J2K but exceeds total or component cap,
 *         -1 = structurally invalid / truncated / wrong Rsiz. */
static int verify_dcp_codestream(const char *path, int fourk, long max_cs,
                                 long max_comp, long *out_size,
                                 long *out_worst_comp)
{
    *out_size = -1;
    *out_worst_comp = -1;
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    long fsz = ftell(f);
    if (fsz < 16 || fsz > 16 * 1024 * 1024 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    size_t len = (size_t)fsz;
    uint8_t *buf = malloc(len);
    if (!buf) {
        fclose(f);
        return -1;
    }
    size_t got = fread(buf, 1, len, f);
    fclose(f);
    if (got != len) {
        free(buf);
        return -1;
    }
    *out_size = fsz;

    /* Must start with SOC (FF 4F) + SIZ (FF 51) and end with EOC (FF D9). */
    if (buf[0] != 0xFF || buf[1] != 0x4F || buf[2] != 0xFF || buf[3] != 0x51
            || buf[len - 2] != 0xFF || buf[len - 1] != 0xD9) {
        free(buf);
        return -1;
    }
    uint16_t lsiz = read_be16(buf + 4);
    if (lsiz < 41 || (size_t)(4 + lsiz) > len) {
        free(buf);
        return -1;
    }
    uint16_t rsiz = read_be16(buf + 6);
    uint16_t expected_rsiz = fourk ? 4 : 3;
    if (rsiz != expected_rsiz) {
        fprintf(stderr,
                "opj-dcp-compress: unexpected Rsiz=%u (expected %u for %s)\n",
                (unsigned)rsiz, (unsigned)expected_rsiz, fourk ? "4K" : "2K");
        free(buf);
        return -1;
    }

    size_t pos = 4 + (size_t)lsiz;
    /* Advance through main-header markers until the first SOT (FF 90). */
    while (pos + 4 <= len) {
        if (buf[pos] != 0xFF) {
            free(buf);
            return -1;
        }
        uint8_t m = buf[pos + 1];
        if (m == 0x90)
            break;
        if (m == 0xD9) {
            free(buf);
            return -1;
        }
        uint16_t mlen = read_be16(buf + pos + 2);
        if (mlen < 2 || pos + 2 + (size_t)mlen > len) {
            free(buf);
            return -1;
        }
        pos += 2 + (size_t)mlen;
    }

    long worst_comp = 0;
    int tp_count = 0;
    while (pos + 12 <= len && buf[pos] == 0xFF && buf[pos + 1] == 0x90) {
        uint16_t lsot = read_be16(buf + pos + 2);
        if (lsot != 10 || read_be16(buf + pos + 4) != 0 || buf[pos + 10] != tp_count) {
            free(buf);
            return -1;
        }
        uint32_t psot = read_be32(buf + pos + 6);
        size_t tp_len = (psot == 0) ? (len - 2 - pos) : (size_t)psot;
        if (!psot || tp_len < 14 || tp_len > len - 2 - pos || read_be16(buf + pos + 12) != 0xFF93) {
            free(buf);
            return -1;
        }
        if (tp_count < 3 && (long)tp_len > worst_comp)
            worst_comp = (long)tp_len;
        tp_count++;
        pos += tp_len;
    }
    free(buf);
    if (tp_count != (fourk ? 6 : 3) || pos != len - 2)
        return -1;
    *out_worst_comp = worst_comp;
    if (fsz <= max_cs && (max_comp <= 0 || worst_comp <= max_comp))
        return 1;
    return 0;
}

static int publish_staged_file(const char *staged, const char *dest)
{
#ifdef _WIN32
    if (!MoveFileExA(staged, dest, 0)) {
        fprintf(stderr, "opj-dcp-compress: failed to publish %s\n", dest);
        remove(staged);
        return 0;
    }
    return 1;
#else
    if (!link(staged, dest)) {
        if (unlink(staged) != 0) perror("removing staging file");
        return 1;
    }
    /* Some destination filesystems do not support hard links. Copy only
     * the verified file into an exclusively created name on those volumes. */
    int good = 0;
    if (errno == EPERM || errno == EOPNOTSUPP || errno == ENOSYS || errno == EXDEV) {
        FILE *src = fopen(staged, "rb");
        FILE *dst = src ? fopen(dest, "wbx") : NULL;
        if (dst) {
            unsigned char block[65536];
            size_t n;
            while ((n = fread(block, 1, sizeof(block), src)) != 0) {
                if (fwrite(block, 1, n, dst) != n) break;
            }
            good = !n && feof(src) && !ferror(src);
            if (fclose(dst) != 0) good = 0;
            if (!good) unlink(dest);
        }
        if (src) fclose(src);
    }
    if (!good) fprintf(stderr, "cannot create %s (choose a new output name)\n", dest);
    if (unlink(staged) != 0) perror("removing staging file");
    return good;
#endif
}

static int encode_image(opj_image_t *image, const char *out, int fps,
                        double mbps, int fourk, double quality, double qstep,
                        int threads, int max_comp_override)
{
    opj_cparameters_t params;
    opj_set_default_encoder_parameters(&params);
    params.rsiz = fourk ? OPJ_PROFILE_CINEMA_4K : OPJ_PROFILE_CINEMA_2K;
    if (fourk)
        params.numresolution = 7;
    params.max_cs_size = (int)(mbps * 1000000.0 / 8.0 / fps);
    params.max_comp_size = (max_comp_override > 0)
        ? max_comp_override
        : (int)(params.max_cs_size / 1.25);
    params.tcp_numlayers = 1;
    params.tcp_mct = 1;
    if (quality > 0) {
        /* Constant-quality VBR: distortion-targeted allocation (PSNR dB)
         * instead of filling the byte budget. max_cs_size stays as the
         * DCI cap; encode_image_capped() re-encodes rate-capped if a
         * frame's quality target does not fit the budget. */
        params.cp_fixed_quality = OPJ_TRUE;
        params.tcp_distoratio[0] = (float)quality;
    }
    /* asdcplib rejects frames wrapped from codestreams with no comment */
    params.cp_comment = strdup("dcp-tool opj-dcp-compress");

    opj_codec_t *codec = opj_create_compress(OPJ_CODEC_J2K);
    if (!codec) {
        fprintf(stderr, "cannot create encoder\n");
        free(params.cp_comment);
        return 0;
    }
    opj_set_error_handler(codec, error_cb, NULL);
    opj_set_warning_handler(codec, quiet_cb, NULL);
    opj_set_info_handler(codec, quiet_cb, NULL);

    int ok = opj_setup_encoder(codec, &params, image);
    /* OpenJPEG requires this after setup and before start_compress. It
     * defaults to one encoder thread. Keep the frame stream and codestream
     * contract unchanged, but let DWT/tier-1 work use the caller's bounded
     * CPU budget inside this same encode pass. */
    if (ok && threads > 1 && (!opj_has_thread_support()
                             || !opj_codec_set_threads(codec, threads))) {
        fprintf(stderr,
                "linked OpenJPEG cannot provide %d encoder threads\n",
                threads);
        ok = 0;
    }
    char gb[32], qs[48];
    snprintf(gb, sizeof(gb), "GUARD_BITS=%d", fourk ? 2 : 1);
    const char *extra[3] = { gb, NULL, NULL };
    if (qstep > 0) {
        /* Direct quantizer control (Kakadu Qstep semantics) via the local
         * libopenjp2 QSTEP patch (openjpeg-qstep.patch). A stock library
         * rejects the option, so an unpatched build fails visibly here
         * instead of silently rate-filling. max_cs_size stays as the
         * ceiling, mirroring Creslengths on the Kakadu path. */
        snprintf(qs, sizeof(qs), "QSTEP=%.17g", qstep);
        extra[1] = qs;
    }
    if (ok)
        ok = opj_encoder_set_extra_options(codec, extra);

    opj_stream_t *stream = NULL;
    if (ok)
        stream = opj_stream_create_default_file_stream(out, OPJ_FALSE);
    /* Opening created or truncated the output, so from here on a failure
     * leaves this attempt's own partial file. Before that -- a setup
     * failure, or an output that could not be opened (a directory, a file
     * it may not write) -- whatever is at that path is not its own. */
    const int opened = stream != NULL;
    if (!stream) {
        fprintf(stderr, "cannot open output %s\n", out);
        ok = 0;
    }
    if (ok)
        ok = opj_start_compress(codec, image, stream)
            && opj_encode(codec, stream)
            && opj_end_compress(codec, stream);

    if (stream)
        opj_stream_destroy(stream);
    opj_destroy_codec(codec);
    free(params.cp_comment);
    if (!ok) {
        fprintf(stderr, "encode failed\n");
        if (opened)
            remove_own_output(out);
    }
    return ok;
}

static long file_size_of(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    long size = ftell(f);
    fclose(f);
    return size;
}

#ifdef _WIN32
/* Windows has no fork(), so the two things the forked child provided are
 * split apart here:
 *   - a pristine copy of the image for every attempt (the encoder mutates
 *     component data): clone_image() + an in-process encode;
 *   - crash isolation for the quality-mode allocator (it can SEGV outright
 *     on unreachable distortion targets): re-exec this same binary with a
 *     hidden --encode-one child mode, one frame per child process. Rate
 *     mode never showed that crash and stays in-process, so the per-frame
 *     process-spawn cost is confined to quality (VBR) builds. */

static opj_image_t *clone_image(const opj_image_t *image)
{
    uint32_t w = image->comps[0].w, h = image->comps[0].h;
    opj_image_t *copy = make_xyz12_image(w, h);
    if (!copy)
        return NULL;
    for (int c = 0; c < 3; c++)
        memcpy(copy->comps[c].data, image->comps[c].data,
               (size_t)w * h * sizeof(OPJ_INT32));
    return copy;
}

/* Frame handoff to the child: the dump_xyz_frame() 16-bit layout
 * (12-bit codes << 4), which round-trips exactly through >> 4. */
static int write_xyz_handoff(const char *path, const opj_image_t *image)
{
    uint32_t w = image->comps[0].w, h = image->comps[0].h;
    uint16_t *row = malloc((size_t)w * 3 * sizeof(uint16_t));
    FILE *f = fopen(path, "wbx");
    int ok = row != NULL && f != NULL;
    for (uint32_t y = 0; ok && y < h; y++) {
        for (uint32_t x = 0; x < w; x++)
            for (int c = 0; c < 3; c++)
                row[x * 3 + c] =
                    (uint16_t)(image->comps[c].data[y * w + x] << 4);
        ok = fwrite(row, sizeof(uint16_t), (size_t)w * 3, f) == (size_t)w * 3;
    }
    if (f && fclose(f) != 0)
        ok = 0;
    free(row);
    if (!ok) {
        fprintf(stderr, "cannot write frame handoff %s\n", path);
        if (f) remove(path);
    }
    return ok;
}

static int spawn_encode_child(const opj_image_t *image, const char *out,
                              int fps, double mbps, int fourk, double quality,
                              int threads)
{
    char self[MAX_PATH];
    if (!GetModuleFileNameA(NULL, self, sizeof(self))) {
        fprintf(stderr, "cannot resolve own executable path\n");
        return 0;
    }
    char handoff[4096];
    if (snprintf(handoff, sizeof(handoff), "%s.xyztmp", out) >=
            (int)sizeof(handoff)) {
        fprintf(stderr, "handoff path is too long\n");
        return 0;
    }
    if (!write_xyz_handoff(handoff, image))
        return 0;
    /* _spawnl joins arguments with spaces, so path arguments need their
     * own quotes to survive spaces in scratch/output directories. */
    char qself[MAX_PATH + 2], qhandoff[4100], qout[4100];
    snprintf(qself, sizeof(qself), "\"%s\"", self);
    snprintf(qhandoff, sizeof(qhandoff), "\"%s\"", handoff);
    snprintf(qout, sizeof(qout), "\"%s\"", out);
    char sw[16], sh[16], sfps[16], smbps[32], sfourk[4], squality[32];
    char sthreads[16];
    snprintf(sw, sizeof(sw), "%u", image->comps[0].w);
    snprintf(sh, sizeof(sh), "%u", image->comps[0].h);
    snprintf(sfps, sizeof(sfps), "%d", fps);
    snprintf(smbps, sizeof(smbps), "%.9g", mbps);
    snprintf(sfourk, sizeof(sfourk), "%d", fourk);
    snprintf(squality, sizeof(squality), "%.9g", quality);
    snprintf(sthreads, sizeof(sthreads), "%d", threads);
    intptr_t status = _spawnl(_P_WAIT, self, qself, "--encode-one",
                              qhandoff, qout, sw, sh, sfps, smbps, sfourk,
                              squality, sthreads, NULL);
    remove(handoff);
    return status == 0;
}

/* Returns as the POSIX version below. A failed quality child counts as one
 * that may have left output, so the parent removes after it as before. */
static int encode_image_once(opj_image_t *image, const char *out, int fps,
                             double mbps, int fourk, double quality,
                             double qstep, int threads, int max_comp_override)
{
    if (quality > 0)
        return spawn_encode_child(
            image, out, fps, mbps, fourk, quality, threads
        ) ? 1 : -1;
    opj_image_t *copy = clone_image(image);
    if (!copy) {
        fprintf(stderr, "cannot allocate encode working copy\n");
        return 0;
    }
    int ok = encode_image(
        copy, out, fps, mbps, fourk, quality, qstep, threads, max_comp_override
    );
    opj_image_destroy(copy);
    return ok;
}
#else /* !_WIN32 */
/* 1: the frame was written. 0: the attempt failed and has already removed
 * whatever it opened (encode_image does that). -1: it stopped abnormally,
 * a crash, and may have left its partial file at the output path. */
static int encode_image_once(opj_image_t *image, const char *out, int fps,
                             double mbps, int fourk, double quality,
                             double qstep, int threads, int max_comp_override)
{
    /* Encode in a forked child: libopenjp2's fixed-quality allocator can
     * SEGV outright when the distortion target is above what the frame
     * can reach at any rate (seen on grain-like content), and the encoder
     * also mutates the image's component data, so a retry needs a clean
     * copy anyway -- the child's copy-on-write memory provides both. */
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return 0;
    }
    if (pid == 0)
        _exit(encode_image(
            image, out, fps, mbps, fourk, quality, qstep, threads,
            max_comp_override
        ) ? 0 : 1);
    int status = 0;
    pid_t wr;
    do {
        wr = waitpid(pid, &status, 0);
    } while (wr < 0 && errno == EINTR);
    if (wr < 0)
        return -1;
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
        return 1;
    return WIFEXITED(status) && WEXITSTATUS(status) == 1 ? 0 : -1;
}
#endif /* _WIN32 */

/* Child side of the Windows quality-mode isolation; compiled on every
 * platform so the handoff round-trip stays testable on Linux. Reads one
 * write_xyz_handoff()-format frame and encodes it; exit 0 on success. */
static int run_encode_one(int argc, char **argv)
{
    if (argc != 11) {
        fprintf(stderr, "--encode-one: bad arguments\n");
        return 2;
    }
    const char *handoff = argv[2], *out = argv[3];
    uint32_t w = 0, h = 0;
    int fps = 0, fourk = 0, threads = 0;
    double mbps = 0.0, quality = 0.0;
    if (!parse_u32_strict(argv[4], &w) || !parse_u32_strict(argv[5], &h)
            || !parse_int_strict(argv[6], &fps)
            || !parse_double_strict(argv[7], &mbps)
            || !parse_int_strict(argv[8], &fourk)
            || !parse_double_strict(argv[9], &quality)
            || !parse_int_strict(argv[10], &threads)
            || !validate_cinema_geometry(w, h, fourk != 0)
            || fps < 1 || fps > 120 || !(mbps > 0.0 && mbps <= 1000.0)
            || threads < 1 || threads > MAX_ENCODER_THREADS) {
        fprintf(stderr, "--encode-one: bad geometry\n");
        return 2;
    }
    opj_image_t *image = make_xyz12_image(w, h);
    uint16_t *row = malloc((size_t)w * 3 * sizeof(uint16_t));
    FILE *f = fopen(handoff, "rb");
    int ok = image != NULL && row != NULL && f != NULL;
    if (!ok)
        fprintf(stderr, "--encode-one: cannot open %s\n", handoff);
    for (uint32_t y = 0; ok && y < h; y++) {
        ok = fread(row, sizeof(uint16_t), (size_t)w * 3, f) == (size_t)w * 3;
        for (uint32_t x = 0; ok && x < w; x++)
            for (int c = 0; c < 3; c++)
                image->comps[c].data[(size_t)y * w + x] = row[x * 3 + c] >> 4;
    }
    if (f)
        fclose(f);
    free(row);
    if (ok)
        ok = encode_image(
            image, out, fps, mbps, fourk != 0, quality, 0.0, threads, 0
        );
    if (image)
        opj_image_destroy(image);
    return ok ? 0 : 1;
}

static int make_stage_path(const char *dest, int attempt, char *buf,
                           size_t buf_sz)
{
    const char *slash = strrchr(dest, '/');
#ifdef _WIN32
    const char *bslash = strrchr(dest, '\\');
    if (bslash && (!slash || bslash > slash))
        slash = bslash;
    unsigned long pid = (unsigned long)_getpid();
#else
    unsigned long pid = (unsigned long)getpid();
#endif
    int n;
    if (slash) {
        size_t dir_len = (size_t)(slash - dest);
        n = snprintf(buf, buf_sz, "%.*s/.%s.%lu.%d.tmp",
                     (int)dir_len, dest, slash + 1, pid, attempt);
    } else {
        n = snprintf(buf, buf_sz, ".%s.%lu.%d.tmp", dest, pid, attempt);
    }
    if (n <= 0 || (size_t)n >= buf_sz)
        return 0;
    /* Reserve the staging name before handing it to the file-based codec. */
    FILE *claim = fopen(buf, "wbx");
    if (!claim) {
        perror("cannot reserve temporary output");
        return 0;
    }
    if (fclose(claim) != 0) {
        remove(buf);
        return 0;
    }
    return 1;
}

static int encode_image_capped(opj_image_t *image, const char *out, int fps,
                               double mbps, int fourk, double quality,
                               double qstep, int threads)
{
    long cap = (long)floor(mbps * 1000000.0 / 8.0 / fps);
    /* DCI 4.3.3 caps each 2K colour component at 200 Mbit/s. Checking against
     * that DCI ceiling (when mbps <= 250) catches libopenjp2's 14-byte SOT+SOD
     * overshoot at -b 250 while leaving lower-bitrate and 3D-per-eye calls
     * bit-identical to attempt 0. */
    long comp_cap = (mbps <= 250.0)
        ? (long)floor(200000000.0 / 8.0 / fps)
        : 0;
    char staged[4096];

    if (quality > 0) {
        if (!make_stage_path(out, 99, staged, sizeof(staged))) {
            fprintf(stderr, "opj-dcp-compress: cannot reserve staging path\n");
            return 0;
        }
        int tried = encode_image_once(
            image, staged, fps, mbps, fourk, quality, 0.0, threads, 0);
        if (tried > 0) {
            long size = -1, worst_comp = -1;
            int v = verify_dcp_codestream(
                staged, fourk, cap, comp_cap, &size, &worst_comp);
            if (v == 1)
                return publish_staged_file(staged, out);
        }
        remove_own_output(staged);
    }
    /* libopenjp2 can overshoot its whole-frame cap by a few bytes and counts
     * max_comp_size on packet bytes only (omitting the 14-byte SOT+SOD
     * tile-part header). Attempt 0 keeps the exact original params so already-
     * compliant frames remain bit-identical; if verify_dcp_codestream() sees
     * a total or component overshoot, tighten and retry cleanly. */
    double attempt_mbps = mbps;
    int comp_override = 0;
    for (int attempt = 0; attempt < 5; attempt++) {
        if (!make_stage_path(out, attempt, staged, sizeof(staged))) {
            fprintf(stderr, "opj-dcp-compress: cannot reserve staging path\n");
            return 0;
        }
        if (encode_image_once(image, staged, fps, attempt_mbps, fourk, 0.0,
                              qstep, threads, comp_override) <= 0) {
            remove_own_output(staged);
            return 0;
        }
        long size = -1, worst_comp = -1;
        int v = verify_dcp_codestream(
            staged, fourk, cap, comp_cap, &size, &worst_comp);
        if (v == 1)
            return publish_staged_file(staged, out);
        remove_own_output(staged);
        if (v < 0) {
            fprintf(stderr,
                    "opj-dcp-compress: invalid or non-cinema codestream\n");
            return 0;
        }
        if (comp_cap > 0 && worst_comp > comp_cap) {
            /* Reserve the 14-byte SOT+SOD header (and shrink slightly if still
             * tight on a subsequent retry). */
            long target = (comp_override > 0)
                ? (long)(comp_override * 0.998)
                : (comp_cap - 14);
            if (target < 1024)
                break;
            comp_override = (int)target;
        }
        if (size > cap)
            attempt_mbps *= 0.998;
    }
    fprintf(stderr,
            "cannot fit frame under %ld bytes (component cap %ld bytes)\n",
            cap, comp_cap);
    return 0;
}

int main(int argc, char **argv)
{
    binary_stdio();
    if (argc > 1 && !strcmp(argv[1], "--encode-one"))
        return run_encode_one(argc, argv);
    if (argc == 2 && !strcmp(argv[1], "--version")) {
        /* Report both the CLI and the linked OpenJPEG versions. */
        printf("opj-dcp-compress 0.1.0 (OpenJPEG %s + QSTEP)\n", opj_version());
        return 0;
    }
    const char *in = NULL, *out = NULL;
    const char *out_dir = NULL;
    const char *dump_dir = NULL;
    int fps = 24;
    double mbps = 240.0;
    double quality = 0.0;
    /* This is also the safety fallback if a PSNR attempt is unusable.
     * A bitrate on its own is a ceiling, never a request to fill frames. */
    double qstep = 1.0 / 256.0;
    int fourk = 0;
    int raw = 0;
    const char *preset_name = "xyz";
    const char *limit_name = NULL;
    const char *limit_mode = "compress";
    int convert_pixel = 0;
    int encoder_threads = 1;
    unsigned long test_rgb[3] = {0, 0, 0};
    uint32_t width = 0, height = 0;

    int has_quality = 0;
    int has_qstep = 0;
    int bad_num = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            printf(
                "usage: opj-dcp-compress -i in.tiff -o out.j2c"
                " [-r fps] [-b Mbit/s] [-q PSNR-dB | --qstep step] [--threads N] [-4k]\n"
                "       opj-dcp-compress --raw -i - -d output-dir"
                " -W width -H height [-c preset] [--gamut-limit preset"
                " [--gamut-map clip|compress|error]] [-r fps] [-b Mbit/s]"
                " [-q PSNR-dB | --qstep step] [--threads N] [-4k] [--dump-xyz dir]\n"
                "       opj-dcp-compress [--gamut-limit preset"
                " [--gamut-map mode]] --convert-pixel preset R16 G16 B16\n"
                "       opj-dcp-compress --capabilities | --version | --help\n"
                "  -c presets: rec709-22, rec709-22exact, rec709-24, rec1886, srgb,"
                " rec709-26, p3-d65, display-p3, p3-d60, p3-d61, p3-dci,"
                " rec2020-22, rec2020-24, rec2020-26, rec2100-hlg-bt2446a,"
                " rec601-625-24, rec601-525-24, xyz, xyz12\n"
                "  -b: max Mbit/s in (0, 250], default 240 (per-component cap also enforced)\n"
                "  -q: constant-quality VBR (PSNR dB, 20-80); -b stays the DCI cap\n"
                "  --qstep: base quantization step in [1e-5, 2] (default 0.00390625 = 1/256)\n"
                "  --threads: OpenJPEG encoder threads per frame (1-64)\n"
                "  TIFF mode expects uncompressed 16-bit interleaved unsigned MSB-aligned XYZ12.\n");
            return 0;
        }
        else if (!strcmp(argv[i], "--capabilities")) {
            /* Machine-readable feature tokens, one per line; probed by
             * dcp_tool so an older externally supplied binary is treated
             * like a missing feature rather than failing mid-build. */
            printf("tiff\nraw\n4k\nquality\ngamut-limit\nconvert-pixel\n"
                   "dump-xyz\n"
                   /* Interleaved XYZ12 in the upper bits of each 16-bit word. */
                   "xyz12\n"
                   /* -c rec2100-hlg-bt2446a: HLG tone-mapped for cinema */
                   "hlg-bt2446a\n"
                   /* Display P3 uses P3-D65 chromaticities and the sRGB curve. */
                   "display-p3\n"
#ifdef OPJ_DCP_HAVE_QSTEP
                   "qstep\n"
#endif
#ifdef OPJ_DCP_DETERMINISTIC_FP
                   /* Strict floating point and scalar wavelet kernels. */
                   "deterministic\n"
#endif
                  );
            if (opj_has_thread_support())
                printf("threads\n");
            return 0;
        }
        else if (!strcmp(argv[i], "-i") && i + 1 < argc) in = argv[++i];
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "-d") && i + 1 < argc) out_dir = argv[++i];
        else if (!strcmp(argv[i], "-r") && i + 1 < argc) {
            if (!parse_int_strict(argv[++i], &fps)) bad_num = 1;
        }
        else if (!strcmp(argv[i], "-b") && i + 1 < argc) {
            if (!parse_double_strict(argv[++i], &mbps)) bad_num = 1;
        }
        else if (!strcmp(argv[i], "-q") && i + 1 < argc) {
            has_quality = 1;
            if (!parse_double_strict(argv[++i], &quality)) bad_num = 1;
        }
        else if (!strcmp(argv[i], "--qstep") && i + 1 < argc) {
            has_qstep = 1;
            if (!parse_double_strict(argv[++i], &qstep)) bad_num = 1;
        }
        else if (!strcmp(argv[i], "--threads") && i + 1 < argc) {
            if (!parse_int_strict(argv[++i], &encoder_threads)) bad_num = 1;
        }
        else if (!strcmp(argv[i], "-W") && i + 1 < argc) {
            if (!parse_u32_strict(argv[++i], &width)) bad_num = 1;
        }
        else if (!strcmp(argv[i], "-H") && i + 1 < argc) {
            if (!parse_u32_strict(argv[++i], &height)) bad_num = 1;
        }
        else if (!strcmp(argv[i], "-c") && i + 1 < argc) preset_name = argv[++i];
        else if (!strcmp(argv[i], "--gamut-limit") && i + 1 < argc) limit_name = argv[++i];
        else if (!strcmp(argv[i], "--gamut-map") && i + 1 < argc) limit_mode = argv[++i];
        else if (!strcmp(argv[i], "--convert-pixel") && i + 4 < argc) {
            convert_pixel = 1;
            preset_name = argv[++i];
            uint32_t r = 0, g = 0, b = 0;
            if (!parse_u32_strict(argv[++i], &r)
                    || !parse_u32_strict(argv[++i], &g)
                    || !parse_u32_strict(argv[++i], &b)) {
                bad_num = 1;
            } else {
                test_rgb[0] = r;
                test_rgb[1] = g;
                test_rgb[2] = b;
            }
        }
        else if (!strcmp(argv[i], "--dump-xyz") && i + 1 < argc)
            dump_dir = argv[++i];
        else if (!strcmp(argv[i], "--raw")) raw = 1;
        else if (!strcmp(argv[i], "-4k")) fourk = 1;
        else {
            fprintf(stderr,
                "usage: opj-dcp-compress -i in.tiff -o out.j2c"
                " [-r fps] [-b Mbit/s] [-q PSNR-dB | --qstep step] [--threads N] [-4k]\n"
                "       opj-dcp-compress --raw -i - -d output-dir"
                " -W width -H height [-c preset] [--gamut-limit preset"
                " [--gamut-map clip|compress|error]] [-r fps] [-b Mbit/s]"
                " [-q PSNR-dB | --qstep step] [--threads N] [-4k] [--dump-xyz dir]\n"
                "       opj-dcp-compress [--gamut-limit preset"
                " [--gamut-map mode]] --convert-pixel preset R16 G16 B16\n"
                "       opj-dcp-compress --capabilities | --version | --help\n");
            return 2;
        }
    }
    if (bad_num) {
        fprintf(stderr, "opj-dcp-compress: invalid numeric argument\n");
        return 2;
    }
    struct gamut_limit limit_storage;
    struct gamut_limit *limit = NULL;
    if (limit_name != NULL) {
        if (transfer_is_xyz(find_preset(preset_name))) {
            fprintf(stderr,
                    "--gamut-limit needs a source colour preset (-c), not "
                    "xyz passthrough\n");
            return 2;
        }
        if (!init_gamut_limit(&limit_storage, limit_name, limit_mode))
            return 2;
        limit = &limit_storage;
    }
    if (convert_pixel) {
        const struct colour_preset *preset = find_preset(preset_name);
        double matrix[9];
        if (!preset || transfer_is_xyz(preset)
                || !rgb_to_xyz_matrix(preset, matrix)
                || test_rgb[0] > 65535 || test_rgb[1] > 65535
                || test_rgb[2] > 65535) {
            fprintf(stderr, "opj-dcp-compress: bad pixel conversion arguments\n");
            return 2;
        }
        uint16_t rgb[3] = {
            (uint16_t)test_rgb[0], (uint16_t)test_rgb[1], (uint16_t)test_rgb[2]
        };
        int xyz[3];
        if (limit != NULL) {
            if (!convert_rgb_pixel_limited(rgb, preset, matrix,
                                           limit->to_rgb, limit->from_rgb,
                                           limit->mode, xyz, &limit->stats)) {
                print_gamut_stats(limit);
                fprintf(stderr, "out-of-gamut pixel rejected by error policy\n");
                return 3;
            }
            printf("%d %d %d\n", xyz[0], xyz[1], xyz[2]);
            print_gamut_stats(limit);
            return 0;
        }
        convert_rgb_pixel(rgb, preset, matrix, xyz);
        printf("%d %d %d\n", xyz[0], xyz[1], xyz[2]);
        return 0;
    }
    if (!in || !*in || fps < 1 || fps > 120
            || !(mbps > 0.0 && mbps <= 1000.0)
            || encoder_threads < 1 || encoder_threads > MAX_ENCODER_THREADS
            || (has_quality && !(quality >= 20.0 && quality <= 80.0))
            || (has_qstep && !(qstep >= 1e-5 && qstep <= 2.0))
            || (dump_dir != NULL && !*dump_dir)
            || (raw ? (!out_dir || !*out_dir || !width || !height)
                    : (!out || !*out))) {
        fprintf(stderr, "opj-dcp-compress: bad arguments\n");
        return 2;
    }
    if (has_qstep && has_quality) {
        fprintf(stderr,
                "-q (constant quality) and --qstep (direct quantizer) are "
                "mutually exclusive\n");
        return 2;
    }
    if (mbps > 250.0) {
        fprintf(stderr,
                "opj-dcp-compress: bitrate %.3f Mbit/s exceeds DCI 250 Mbit/s maximum\n",
                mbps);
        return 2;
    }
    if (raw && !validate_cinema_geometry(width, height, fourk))
        return 2;
    if (!raw && paths_equal_simple(in, out)) {
        fprintf(stderr, "opj-dcp-compress: input and output paths must differ\n");
        return 2;
    }
    if (encoder_threads > 1 && !opj_has_thread_support()) {
        fprintf(stderr,
                "linked OpenJPEG has no thread support; use --threads 1\n");
        return 2;
    }

    if (raw) {
        const struct colour_preset *preset = find_preset(preset_name);
        double matrix[9] = {0};
        if (!preset) {
            fprintf(stderr, "unknown colour conversion '%s'\n", preset_name);
            return 2;
        }
        if (!transfer_is_xyz(preset) && !rgb_to_xyz_matrix(preset, matrix)) {
            fprintf(stderr, "cannot build colour matrix for '%s'\n", preset_name);
            return 2;
        }
        FILE *input = !strcmp(in, "-") ? stdin : fopen(in, "rb");
        if (!input) {
            fprintf(stderr, "cannot open raw input %s\n", in);
            return 1;
        }
        uint16_t *row = malloc((size_t)width * 3 * sizeof(uint16_t));
        if (!row) {
            fprintf(stderr, "cannot allocate raw frame buffer\n");
            free(row);
            if (input != stdin) fclose(input);
            return 1;
        }
        int frame = 0;
        int status = 1;
        while (status == 1) {
            /* OpenJPEG mutates image component state during setup/encode;
             * give every codestream a fresh image, just like file mode. */
            opj_image_t *image = make_xyz12_image(width, height);
            if (!image) {
                fprintf(stderr, "cannot allocate raw frame image\n");
                status = -1;
                break;
            }
            status = read_raw_frame(
                input, image, row, width, height, preset, matrix, limit
            );
            if (status != 1) {
                opj_image_destroy(image);
                break;
            }
            if (dump_dir != NULL
                    && !dump_xyz_frame(dump_dir, frame, image, row,
                                       width, height)) {
                status = -1;
                opj_image_destroy(image);
                break;
            }
            char path[4096];
            int n = snprintf(path, sizeof(path), "%s/f%06d.j2c", out_dir, frame + 1);
            if (n < 0 || (size_t)n >= sizeof(path)) {
                fprintf(stderr, "output path is too long\n");
                status = -1;
                opj_image_destroy(image);
                break;
            }
            if (!encode_image_capped(image, path, fps, mbps, fourk, quality,
                                     qstep, encoder_threads)) {
                status = -1;
                opj_image_destroy(image);
                break;
            }
            opj_image_destroy(image);
            frame++;
            printf("frame=%d\n", frame);
            fflush(stdout);
        }
        free(row);
        if (input != stdin) fclose(input);
        if (limit != NULL && status >= 0)
            print_gamut_stats(limit);
        if (status < 0)
            return 1;
        if (frame == 0) {
            fprintf(stderr, "raw input contained no frames\n");
            return 1;
        }
        return 0;
    }

    if (limit != NULL) {
        fprintf(stderr, "--gamut-limit is a raw-mode option (TIFF input is "
                        "already X'Y'Z')\n");
        return 2;
    }
    if (dump_dir != NULL) {
        fprintf(stderr, "--dump-xyz is a raw-mode option (TIFF input is "
                        "already X'Y'Z')\n");
        return 2;
    }

    opj_image_t *image = read_tiff_xyz12(in);
    if (!image)
        return 1;
    if (!validate_cinema_geometry(image->comps[0].w, image->comps[0].h, fourk)) {
        opj_image_destroy(image);
        return 2;
    }
    int ok = encode_image_capped(
        image, out, fps, mbps, fourk, quality, qstep, encoder_threads
    );
    opj_image_destroy(image);
    return ok ? 0 : 1;
}
