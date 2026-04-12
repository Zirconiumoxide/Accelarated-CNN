/*
 * quantize.c
 * ----------
 * Converts normalised float pixel planes ([0.0 … 1.0]) into Q4.4
 * signed 8-bit fixed-point values.
 *
 * Q4.4 format (int8_t):
 * ┌───────────────────────────────────────────────────────┐
 * │  bit 7  │ bit 6  bit 5  bit 4  │  bit 3 … bit 0      │
 * │  sign   │    integer part       │  fractional part     │
 * │         │    (3 bits + sign)    │  (4 bits, /16)       │
 * └───────────────────────────────────────────────────────┘
 *
 *  value  = (int_part) + (frac_bits / 16)
 *  range  : -8.0 … +7.9375   (step 0.0625)
 *
 * Strategy:
 *   • Float [0,1] is first mapped to a symmetric signed range by scaling:
 *       scaled = float_val * Q44_SCALE    (multiply by 16)
 *   • Then rounded and clamped to [-128, 127].
 *   • This keeps the full [0, 1] range representable as [0x00 … 0x10]
 *     (0.0 → 0, 1.0 → 16 = 0x10) with sub-pixel precision.
 *
 * Kernel weights are typically in [-1, +1] and should be pre-scaled to
 * fill the Q4.4 range before calling float_to_q44().
 */

#include "fpga_conv.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* ── float_to_q44 ─────────────────────────────────────────────────────────
 * Converts a single float to Q4.4 with round-to-nearest and saturation.
 *
 * Caller is responsible for ensuring the input is in the representable
 * range [-8.0, +7.9375]; values outside are saturated.
 * ────────────────────────────────────────────────────────────────────────── */
int8_t float_to_q44(float v)
{
    /* Scale by 2^4 = 16, round to nearest integer */
    float scaled = v * (float)Q44_SCALE;
    int   rounded = (int)roundf(scaled);

    /* Saturate to int8_t range [-128, 127] */
    if (rounded > Q44_MAX) rounded = Q44_MAX;
    if (rounded < Q44_MIN) rounded = Q44_MIN;

    return (int8_t)rounded;
}

/* ── q44_to_float ─────────────────────────────────────────────────────────
 * Inverse: recovers approximate float from Q4.4 (useful for verification).
 * ────────────────────────────────────────────────────────────────────────── */
float q44_to_float(int8_t v)
{
    return (float)v / (float)Q44_SCALE;
}

/* ── quantize_q44 ─────────────────────────────────────────────────────────
 * Quantises all three channel planes from float to Q4.4.
 *
 * Parameters:
 *   src  — float ChannelPlanes (values in [0.0, 1.0])
 *   out  — caller-supplied QuantImage; int8_t arrays allocated here
 *
 * Returns:
 *   CONV_OK        on success
 *   CONV_ERR_PARAM if src/out is NULL
 *   CONV_ERR_ALLOC if malloc fails
 *
 * Notes:
 *   • Pixel values in [0.0, 1.0] map to Q4.4 values [0, 16] (0x00–0x10).
 *   • Resolution: 1/16 = 0.0625 ≈ 0.4 DN on an 8-bit sensor — sufficient
 *     for image data; kernel weights typically need the full signed range.
 *   • Quantisation error stats are printed for diagnostics.
 * ────────────────────────────────────────────────────────────────────────── */
ConvStatus quantize_q44(const ChannelPlanes *src, QuantImage *out)
{
    if (!src || !out) {
        fprintf(stderr, "[quantize_q44] NULL argument\n");
        return CONV_ERR_PARAM;
    }
    if (!src->r || !src->g || !src->b) {
        fprintf(stderr, "[quantize_q44] source planes not allocated\n");
        return CONV_ERR_PARAM;
    }

    const int npix = src->width * src->height;

    out->width  = src->width;
    out->height = src->height;
    out->r = (int8_t *)malloc(npix * sizeof(int8_t));
    out->g = (int8_t *)malloc(npix * sizeof(int8_t));
    out->b = (int8_t *)malloc(npix * sizeof(int8_t));

    if (!out->r || !out->g || !out->b) {
        fprintf(stderr, "[quantize_q44] malloc failed\n");
        free(out->r); free(out->g); free(out->b);
        out->r = out->g = out->b = NULL;
        return CONV_ERR_ALLOC;
    }

    /* Quantise with error accumulation for diagnostics */
    double err_r = 0.0, err_g = 0.0, err_b = 0.0;
    int    sat_r = 0,   sat_g = 0,   sat_b = 0;   /* saturation counts */

    for (int i = 0; i < npix; i++) {
        int8_t qr = float_to_q44(src->r[i]);
        int8_t qg = float_to_q44(src->g[i]);
        int8_t qb = float_to_q44(src->b[i]);

        out->r[i] = qr;
        out->g[i] = qg;
        out->b[i] = qb;

        err_r += fabs((double)src->r[i] - q44_to_float(qr));
        err_g += fabs((double)src->g[i] - q44_to_float(qg));
        err_b += fabs((double)src->b[i] - q44_to_float(qb));

        /* Count saturations */
        if (qr == Q44_MAX || qr == Q44_MIN) sat_r++;
        if (qg == Q44_MAX || qg == Q44_MIN) sat_g++;
        if (qb == Q44_MAX || qb == Q44_MIN) sat_b++;
    }

    printf("[quantize_q44] %d pixels → Q4.4 (int8_t)\n", npix);
    printf("  Mean abs quant error:  R=%.6f  G=%.6f  B=%.6f\n",
           err_r / npix, err_g / npix, err_b / npix);
    printf("  Saturation count:      R=%d  G=%d  B=%d\n",
           sat_r, sat_g, sat_b);

    return CONV_OK;
}

/* ── free_quant_image ───────────────────────────────────────────────────── */
void free_quant_image(QuantImage *qi)
{
    if (qi) {
        free(qi->r); qi->r = NULL;
        free(qi->g); qi->g = NULL;
        free(qi->b); qi->b = NULL;
        qi->width = qi->height = 0;
    }
}
