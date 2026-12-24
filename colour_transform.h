#ifndef DCP_COLOUR_TRANSFORM_H
#define DCP_COLOUR_TRANSFORM_H

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* TRANSFER_XYZ and TRANSFER_XYZ12 are both "already X'Y'Z', apply no
 * matrix"; they differ only in how a 16-bit raw sample is scaled down to a
 * 12-bit DCDM code. XYZ is full-range 16-bit (an ffmpeg lut3d output);
 * XYZ12 is MSB-aligned 12-bit in a 16-bit word (ffmpeg's xyz12le, and what
 * the TIFF reader accepts), which is a shift and therefore exact. */
/* TRANSFER_HLG_BT2446A is a forward-only HDR source: the three components
 * are tone-mapped together (hlg_bt2446a_display), so it has no per-component
 * transfer and no inverse; the export, inverse-pixel and gamut-limit-target
 * paths refuse it. */
enum transfer_kind { TRANSFER_GAMMA, TRANSFER_SRGB, TRANSFER_XYZ, TRANSFER_XYZ12,
                     TRANSFER_HLG_BT2446A };

struct colour_preset {
    const char *name;
    enum transfer_kind transfer;
    double gamma;
    double red[2], green[2], blue[2], white[2];
};

/* The P3 primaries and the D65 white of the p3-d65 preset, named once:
 * display-p3 is built from the same numbers, never a second copy of them. */
#define P3_D65_CHROMATICITIES \
    {0.68, 0.32}, {0.265, 0.69}, {0.15, 0.06}, {0.3127, 0.3290}

/* Shared by the forward J2K encoder and inverse export helper. The
 * rec2020 family describes SDR wide-gamut masters (BT.2020 primaries, D65,
 * the same pure-gamma family); HLG is one named, tone-mapped source
 * (rec2100-hlg-bt2446a) and PQ is out of scope. */
static const struct colour_preset PRESETS[] = {
    /* The legacy power-law uses 1/0.45. */
    { "rec709-22", TRANSFER_GAMMA, 1.0 / 0.45,
      {0.64, 0.33}, {0.30, 0.60}, {0.15, 0.06}, {0.3127, 0.3290} },
    /* The exact 2.2 curve has its own preset. */
    { "rec709-22exact", TRANSFER_GAMMA, 2.2,
      {0.64, 0.33}, {0.30, 0.60}, {0.15, 0.06}, {0.3127, 0.3290} },
    { "rec709-24", TRANSFER_GAMMA, 2.4,
      {0.64, 0.33}, {0.30, 0.60}, {0.15, 0.06}, {0.3127, 0.3290} },
    /* True piecewise sRGB (IEC 61966-2-1): linear toe below 0.04045,
     * ((v+0.055)/1.055)^2.4 above. gamma field is a 0.0 sentinel --
     * the math branches on the transfer kind, never on this value. */
    { "srgb", TRANSFER_SRGB, 0.0,
      {0.64, 0.33}, {0.30, 0.60}, {0.15, 0.06}, {0.3127, 0.3290} },
    { "rec709-26", TRANSFER_GAMMA, 2.6,
      {0.64, 0.33}, {0.30, 0.60}, {0.15, 0.06}, {0.3127, 0.3290} },
    /* BT.1886 at zero black level uses the rec709-24 calculation. */
    { "rec1886", TRANSFER_GAMMA, 2.4,
      {0.64, 0.33}, {0.30, 0.60}, {0.15, 0.06}, {0.3127, 0.3290} },
    /* Standard-definition masters: BT.601 625-line (EBU Tech 3213)
     * primaries and 525-line (SMPTE C) primaries, D65, displayed through
     * BT.1886 (gamma 2.4). SD has no EOTF of its own; 1886 is what a
     * grading monitor showed. */
    { "rec601-625-24", TRANSFER_GAMMA, 2.4,
      {0.64, 0.33}, {0.29, 0.60}, {0.15, 0.06}, {0.3127, 0.3290} },
    { "rec601-525-24", TRANSFER_GAMMA, 2.4,
      {0.630, 0.340}, {0.310, 0.595}, {0.155, 0.070}, {0.3127, 0.3290} },
    { "p3-d65", TRANSFER_GAMMA, 2.6, P3_D65_CHROMATICITIES },
    /* Display P3 uses p3-d65's primaries and white with the srgb
     * preset's transfer (TRANSFER_SRGB, IEC 61966-2-1 piecewise), which is
     * what an Apple Display P3 picture is. A NEW name, never a change to
     * p3-d65 or srgb; advertised as the "display-p3" capability. */
    { "display-p3", TRANSFER_SRGB, 0.0, P3_D65_CHROMATICITIES },
    { "p3-d60", TRANSFER_GAMMA, 2.6,
      {0.68, 0.32}, {0.265, 0.69}, {0.15, 0.06}, {0.3217, 0.3378} },
    { "p3-d61", TRANSFER_GAMMA, 2.6,
      {0.68, 0.32}, {0.265, 0.69}, {0.15, 0.06}, {0.3198, 0.3360} },
    { "p3-dci", TRANSFER_GAMMA, 2.6,
      {0.68, 0.32}, {0.265, 0.69}, {0.15, 0.06}, {0.3140, 0.3510} },
    { "rec2020-22", TRANSFER_GAMMA, 1.0 / 0.45,
      {0.708, 0.292}, {0.170, 0.797}, {0.131, 0.046}, {0.3127, 0.3290} },
    { "rec2020-24", TRANSFER_GAMMA, 2.4,
      {0.708, 0.292}, {0.170, 0.797}, {0.131, 0.046}, {0.3127, 0.3290} },
    { "rec2020-26", TRANSFER_GAMMA, 2.6,
      {0.708, 0.292}, {0.170, 0.797}, {0.131, 0.046}, {0.3127, 0.3290} },
    /* Rec. ITU-R BT.2100 HLG for SDR cinema. Apply the HLG
     * reference EOTF on a nominal 1 000 cd/m2 display (system gamma 1.2, no
     * black lift), then Report ITU-R BT.2446-1 Method A's tone curve and
     * colour correction for a 100 cd/m2 BT.1886 display, whose relative light
     * the DCP carries as every preset here does. Forward only. */
    { "rec2100-hlg-bt2446a", TRANSFER_HLG_BT2446A, 0.0,
      {0.708, 0.292}, {0.170, 0.797}, {0.131, 0.046}, {0.3127, 0.3290} },
    { "xyz", TRANSFER_XYZ, 1.0,
      {0, 0}, {0, 0}, {0, 0}, {0, 0} },
    /* Bit-exact passthrough: the same >> 4 the TIFF reader does, so a frame
     * encoded from raw xyz12le is the frame encoded from the TIFF of it.
     * Distributed reframing needs that equality; -c xyz cannot give it. */
    { "xyz12", TRANSFER_XYZ12, 1.0,
      {0, 0}, {0, 0}, {0, 0}, {0, 0} },
};

/* Already X'Y'Z': no primaries, no matrix, no gamut limiting. */
static int transfer_is_xyz(const struct colour_preset *p)
{
    return p != NULL
        && (p->transfer == TRANSFER_XYZ || p->transfer == TRANSFER_XYZ12);
}

/* Tone-mapped HDR: forward only, no per-component transfer. */
static int transfer_is_forward_only(const struct colour_preset *p)
{
    return p != NULL && p->transfer == TRANSFER_HLG_BT2446A;
}

static const struct colour_preset *find_preset(const char *name)
{
    size_t count = sizeof(PRESETS) / sizeof(PRESETS[0]);
    for (size_t i = 0; i < count; i++)
        if (!strcmp(PRESETS[i].name, name))
            return &PRESETS[i];
    return NULL;
}

static int invert_3x3(const double m[9], double out[9])
{
    double det = m[0] * (m[4] * m[8] - m[5] * m[7])
               - m[1] * (m[3] * m[8] - m[5] * m[6])
               + m[2] * (m[3] * m[7] - m[4] * m[6]);
    if (fabs(det) < 1e-15)
        return 0;
    out[0] =  (m[4] * m[8] - m[5] * m[7]) / det;
    out[1] = -(m[1] * m[8] - m[2] * m[7]) / det;
    out[2] =  (m[1] * m[5] - m[2] * m[4]) / det;
    out[3] = -(m[3] * m[8] - m[5] * m[6]) / det;
    out[4] =  (m[0] * m[8] - m[2] * m[6]) / det;
    out[5] = -(m[0] * m[5] - m[2] * m[3]) / det;
    out[6] =  (m[3] * m[7] - m[4] * m[6]) / det;
    out[7] = -(m[0] * m[7] - m[1] * m[6]) / det;
    out[8] =  (m[0] * m[4] - m[1] * m[3]) / det;
    return 1;
}

static int rgb_to_xyz_matrix(const struct colour_preset *preset, double out[9])
{
    double primaries[9];
    const double *p[3] = { preset->red, preset->green, preset->blue };
    for (int c = 0; c < 3; c++) {
        if (p[c][1] == 0)
            return 0;
        primaries[c] = p[c][0] / p[c][1];
        primaries[3 + c] = 1.0;
        primaries[6 + c] = (1.0 - p[c][0] - p[c][1]) / p[c][1];
    }
    if (preset->white[1] == 0)
        return 0;
    double white[3] = {
        preset->white[0] / preset->white[1],
        1.0,
        (1.0 - preset->white[0] - preset->white[1]) / preset->white[1]
    };
    double inverse[9];
    if (!invert_3x3(primaries, inverse))
        return 0;
    double scale[3];
    for (int row = 0; row < 3; row++)
        scale[row] = inverse[row * 3] * white[0]
                   + inverse[row * 3 + 1] * white[1]
                   + inverse[row * 3 + 2] * white[2];
    for (int row = 0; row < 3; row++)
        for (int col = 0; col < 3; col++)
            out[row * 3 + col] = primaries[row * 3 + col] * scale[col];
    return 1;
}

static int dcdm_code(double linear_xyz)
{
    double scaled = linear_xyz * (48.0 / 52.37);
    if (scaled < 0.0) scaled = 0.0;
    if (scaled > 1.0) scaled = 1.0;
    return (int)floor(pow(scaled, 1.0 / 2.6) * 4095.0 + 0.5);
}

/* Encoded [0,1] component -> linear light, per the preset's transfer. */
static double transfer_linearize(const struct colour_preset *p, double v)
{
    if (p->transfer == TRANSFER_SRGB)
        return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
    return pow(v, p->gamma);
}

/* Linear [0,1] component -> encoded signal, per the preset's transfer
 * (the inverse of transfer_linearize; used by the export direction). */
static double transfer_encode(const struct colour_preset *p, double v)
{
    if (p->transfer == TRANSFER_SRGB)
        return v <= 0.0031308 ? v * 12.92 : 1.055 * pow(v, 1.0 / 2.4) - 0.055;
    return pow(v, 1.0 / p->gamma);
}

/* BT.2100 Table 5: the HLG OETF's constants; b and c computed from a as the
 * Recommendation defines them (its Note 5c prints them rounded). */
#define HLG_A 0.17883277
#define HLG_B (1.0 - 4.0 * HLG_A)
#define HLG_C (0.5 - HLG_A * log(4.0 * HLG_A))

static double hlg_inverse_oetf(double e)
{
    if (e <= 0.0) return 0.0;
    if (e <= 0.5) return e * e / 3.0;
    return (exp((e - HLG_C) / HLG_A) + HLG_B) / 12.0;
}

/* Report ITU-R BT.2446-1 4.1 (Method A), Tables 2 and 3, from the HLG
 * R'G'B' signal [0,1] to the light of a 100 cd/m2 BT.1886 display relative
 * to its peak, in BT.2020 RGB. The input is the HLG reference EOTF's display
 * light on a nominal 1 000 cd/m2 display (L_HDR), normalised to that peak;
 * the SDR signal Method A produces (0-100 %) is clipped to that range and
 * shown through BT.1886 (gamma 2.4, black 0). Python mirror:
 * dcp_tool.authoring.hlg.bt2446a_display, parity-tested. */
static void hlg_bt2446a_display(const uint16_t *rgb, double out[3])
{
    const double kr = 0.2627, kg = 0.6780, kb = 0.0593;
    double scene[3], display[3], p[3];
    for (int c = 0; c < 3; c++)
        scene[c] = hlg_inverse_oetf(rgb[c] / 65535.0);
    double ys = kr * scene[0] + kg * scene[1] + kb * scene[2];
    double gain = ys > 0.0 ? pow(ys, 1.2 - 1.0) : 0.0;
    for (int c = 0; c < 3; c++) {
        display[c] = gain * scene[c];
        p[c] = pow(display[c], 1.0 / 2.4);
    }
    double y = kr * p[0] + kg * p[1] + kb * p[2];
    double rho_hdr = 1.0 + 32.0 * pow(1000.0 / 10000.0, 1.0 / 2.4);
    double rho_sdr = 1.0 + 32.0 * pow(100.0 / 10000.0, 1.0 / 2.4);
    double yp = log(1.0 + (rho_hdr - 1.0) * y) / log(rho_hdr);
    double yc;
    if (yp <= 0.7399)
        yc = 1.0770 * yp;
    else if (yp < 0.9909)
        yc = -1.1510 * yp * yp + 2.7811 * yp - 0.6302;
    else
        yc = 0.5 * yp + 0.5;
    double ysdr = (pow(rho_sdr, yc) - 1.0) / (rho_sdr - 1.0);
    double f = y > 0.0 ? ysdr / (1.1 * y) : 0.0;
    double cb = f * (p[2] - y) / 1.8814;
    double cr = f * (p[0] - y) / 1.4746;
    double ytmo = ysdr - (0.1 * cr > 0.0 ? 0.1 * cr : 0.0);
    double sdr[3];
    sdr[0] = ytmo + 1.4746 * cr;
    sdr[2] = ytmo + 1.8814 * cb;
    sdr[1] = (ytmo - kr * sdr[0] - kb * sdr[2]) / kg;
    for (int c = 0; c < 3; c++) {
        double v = sdr[c] < 0.0 ? 0.0 : (sdr[c] > 1.0 ? 1.0 : sdr[c]);
        out[c] = pow(v, 2.4);
    }
}

/* A 16-bit encoded pixel as linear light relative to the source display's
 * peak: per component for the SDR transfers (exactly the arithmetic they
 * always had), the three together for a tone-mapped HDR source. */
static void source_linear(const struct colour_preset *preset,
                          const uint16_t *rgb, double out[3])
{
    if (preset->transfer == TRANSFER_HLG_BT2446A) {
        hlg_bt2446a_display(rgb, out);
        return;
    }
    out[0] = transfer_linearize(preset, rgb[0] / 65535.0);
    out[1] = transfer_linearize(preset, rgb[1] / 65535.0);
    out[2] = transfer_linearize(preset, rgb[2] / 65535.0);
}

static void convert_rgb_pixel(const uint16_t *rgb,
                              const struct colour_preset *preset,
                              const double matrix[9], int xyz[3])
{
    double linear[3];
    source_linear(preset, rgb, linear);
    double r = linear[0], g = linear[1], b = linear[2];
    xyz[0] = dcdm_code(matrix[0] * r + matrix[1] * g + matrix[2] * b);
    xyz[1] = dcdm_code(matrix[3] * r + matrix[4] * g + matrix[5] * b);
    xyz[2] = dcdm_code(matrix[6] * r + matrix[7] * g + matrix[8] * b);
}

/* Gamut compression "toward-neutral v1", shared by the inverse exporter
 * (dcp-colour-convert) and the forward --gamut-limit path: move the pixel
 * along the straight line toward the equal-RGB gray at its own relative
 * luminance (clamped to the representable axis). A straight chromaticity
 * line toward the white point preserves dominant-wavelength hue, the mix
 * preserves relative luminance exactly while the anchor is unclamped, and
 * there is no knee: the projection lands on the gamut boundary. Returns
 * the applied scale s (1.0 = untouched); sets *anchor_clamped when the
 * luminance anchor left [0, 1]. */
static double gamut_compress_toward_neutral(double linear[3], double luminance,
                                            int *anchor_clamped)
{
    double gray = luminance;
    int clamped = 0;
    if (gray < 0.0 || gray > 1.0) {
        clamped = 1;
        gray = gray < 0.0 ? 0.0 : 1.0;
    }
    double s = 1.0;
    for (int c = 0; c < 3; c++) {
        double v = linear[c];
        if (v > 1.0) {
            double t = (1.0 - gray) / (v - gray);
            if (t < s) s = t;
        } else if (v < 0.0) {
            double t = gray / (gray - v);
            if (t < s) s = t;
        }
    }
    if (s < 0.0) s = 0.0;
    for (int c = 0; c < 3; c++)
        linear[c] = gray + s * (linear[c] - gray);
    if (anchor_clamped)
        *anchor_clamped = clamped;
    return s;
}

enum limit_mode { LIMIT_CLIP = 0, LIMIT_COMPRESS = 1, LIMIT_ERROR = 2 };

struct gamut_limit_stats {
    uint64_t pixels;
    uint64_t out_of_gamut;
    uint64_t compressed;
    uint64_t anchor_clamped;
    double max_compression;
};

/* Forward conversion limited to a target gamut: source RGB -> linear XYZ,
 * probe the target's linear RGB, and only when the pixel actually leaves
 * [0,1]^3 apply the policy and re-derive XYZ from the mapped target RGB.
 * In-gamut pixels take the direct source->XYZ path, so their codes are
 * bit-identical to an unlimited encode. Returns 0 only when mode is
 * LIMIT_ERROR and the pixel is out of gamut. */
static int convert_rgb_pixel_limited(const uint16_t *rgb,
                                     const struct colour_preset *source,
                                     const double source_matrix[9],
                                     const double target_to_rgb[9],
                                     const double target_from_rgb[9],
                                     int mode, int xyz_out[3],
                                     struct gamut_limit_stats *stats)
{
    double linear_source[3];
    source_linear(source, rgb, linear_source);
    double r = linear_source[0], g = linear_source[1], b = linear_source[2];
    double xyz[3] = {
        source_matrix[0] * r + source_matrix[1] * g + source_matrix[2] * b,
        source_matrix[3] * r + source_matrix[4] * g + source_matrix[5] * b,
        source_matrix[6] * r + source_matrix[7] * g + source_matrix[8] * b,
    };
    double linear[3];
    int out = 0;
    for (int row = 0; row < 3; row++) {
        linear[row] = target_to_rgb[row * 3] * xyz[0]
                    + target_to_rgb[row * 3 + 1] * xyz[1]
                    + target_to_rgb[row * 3 + 2] * xyz[2];
        /* 1e-9 tolerance: matrix round-trip float noise must not count
         * boundary colours (e.g. the shared D65 white) as out of gamut. */
        if (linear[row] < -1e-9 || linear[row] > 1.0 + 1e-9)
            out = 1;
    }
    if (stats)
        stats->pixels++;
    if (!out) {
        xyz_out[0] = dcdm_code(xyz[0]);
        xyz_out[1] = dcdm_code(xyz[1]);
        xyz_out[2] = dcdm_code(xyz[2]);
        return 1;
    }
    if (stats)
        stats->out_of_gamut++;
    if (mode == LIMIT_ERROR)
        return 0;
    if (mode == LIMIT_COMPRESS) {
        int clamped = 0;
        double s = gamut_compress_toward_neutral(linear, xyz[1], &clamped);
        if (stats) {
            stats->compressed++;
            if (clamped)
                stats->anchor_clamped++;
            if (1.0 - s > stats->max_compression)
                stats->max_compression = 1.0 - s;
        }
    } else {
        for (int c = 0; c < 3; c++)
            linear[c] = linear[c] < 0.0 ? 0.0 : (linear[c] > 1.0 ? 1.0 : linear[c]);
    }
    for (int row = 0; row < 3; row++)
        xyz[row] = target_from_rgb[row * 3] * linear[0]
                 + target_from_rgb[row * 3 + 1] * linear[1]
                 + target_from_rgb[row * 3 + 2] * linear[2];
    xyz_out[0] = dcdm_code(xyz[0]);
    xyz_out[1] = dcdm_code(xyz[1]);
    xyz_out[2] = dcdm_code(xyz[2]);
    return 1;
}

/* Forward gamut limiting: a source wider than
 * the projector's gamut (e.g. rec2020-*) is compressed into the target
 * preset's gamut at encode time so WE choose the rendering instead of
 * arbitrary per-projector clipping. Shared by opj-dcp-compress --raw and
 * dcp-colour-convert --forward; the DCP_GAMUT_STATS line is a JSON
 * contract parsed by dcp_tool.authoring -- one copy here so the two
 * binaries cannot drift. */
struct gamut_limit {
    const struct colour_preset *target;
    double to_rgb[9];   /* XYZ -> target linear RGB */
    double from_rgb[9]; /* target linear RGB -> XYZ */
    int mode;           /* enum limit_mode */
    struct gamut_limit_stats stats;
};

static int init_gamut_limit(struct gamut_limit *limit, const char *target_name,
                            const char *mode_name)
{
    limit->target = find_preset(target_name);
    double matrix[9];
    if (!limit->target || transfer_is_xyz(limit->target)
            || transfer_is_forward_only(limit->target)
            || !rgb_to_xyz_matrix(limit->target, matrix)
            || !invert_3x3(matrix, limit->to_rgb)) {
        fprintf(stderr, "unknown or invalid gamut-limit target '%s'\n", target_name);
        return 0;
    }
    memcpy(limit->from_rgb, matrix, sizeof(matrix));
    if (!strcmp(mode_name, "clip")) limit->mode = LIMIT_CLIP;
    else if (!strcmp(mode_name, "compress")) limit->mode = LIMIT_COMPRESS;
    else if (!strcmp(mode_name, "error")) limit->mode = LIMIT_ERROR;
    else {
        fprintf(stderr, "unsupported gamut policy '%s'\n", mode_name);
        return 0;
    }
    memset(&limit->stats, 0, sizeof(limit->stats));
    return 1;
}

static void print_gamut_stats(const struct gamut_limit *limit)
{
    fprintf(stderr,
        "DCP_GAMUT_STATS {\"target\":\"%s\",\"pixels\":%llu"
        ",\"out_of_gamut\":%llu,\"compressed\":%llu"
        ",\"anchor_clamped\":%llu,\"max_compression\":%.17g}\n",
        limit->target->name,
        (unsigned long long)limit->stats.pixels,
        (unsigned long long)limit->stats.out_of_gamut,
        (unsigned long long)limit->stats.compressed,
        (unsigned long long)limit->stats.anchor_clamped,
        limit->stats.max_compression);
}

#endif
