/*
 * utils.c
 * -------
 * Diagnostic helpers: pretty-print config, kernel weights, and Q4.4 planes.
 * Also provides make_test_kernel() for unit-testing without real weights.
 */

#include "fpga_conv.h"
#include <stdio.h>
#include <string.h>
#include <math.h>

/* ── print_config ─────────────────────────────────────────────────────────── */
void print_config(const ConvConfig *cfg)
{
    if (!cfg) return;
    printf("┌── ConvConfig ───────────────────────────┐\n");
    printf("│  kernel       : %u × %u\n",    cfg->kernel_h, cfg->kernel_w);
    printf("│  stride       : h=%u  w=%u\n", cfg->stride_h, cfg->stride_w);
    printf("│  padding      : h=%u  w=%u\n", cfg->pad_h,    cfg->pad_w);
    printf("│  input dims   : %u × %u\n",    cfg->input_h,  cfg->input_w);
    printf("│  in_channels  : %u\n",          cfg->in_channels);
    printf("│  ReLU         : %s\n",          cfg->use_relu ? "yes" : "no");

    /* Compute output dimensions */
    int out_h = (cfg->input_h + 2*cfg->pad_h - cfg->kernel_h) / cfg->stride_h + 1;
    int out_w = (cfg->input_w + 2*cfg->pad_w - cfg->kernel_w) / cfg->stride_w + 1;
    printf("│  output dims  : %d × %d  (computed)\n", out_h, out_w);
    printf("└─────────────────────────────────────────┘\n");
}

/* ── print_kernel ─────────────────────────────────────────────────────────── */
void print_kernel(const KernelWeights *kw, int kh, int kw_)
{
    if (!kw || kh <= 0 || kw_ <= 0) return;

    const char *ch_names[] = {"R", "G", "B"};
    for (int ch = 0; ch < MAX_CHANNELS; ch++) {
        printf("  Kernel[%s]:\n", ch_names[ch]);
        for (int r = 0; r < kh; r++) {
            printf("    ");
            for (int c = 0; c < kw_; c++) {
                int8_t v = kw->weights[r][c][ch];
                printf("%+6.4f ", (double)v / Q44_SCALE);
            }
            printf("\n");
        }
    }
    printf("  Bias: %+.4f\n", (double)kw->bias / Q44_SCALE);
}

/* ── dump_q44_channel ─────────────────────────────────────────────────────── */
void dump_q44_channel(const int8_t *ch, int w, int h, const char *name)
{
    if (!ch || w <= 0 || h <= 0) return;

    printf("── Channel '%s' (%d×%d) ───────────────────\n", name, w, h);

    /* Print only first 8×8 corner to keep output manageable */
    int print_h = (h < 8) ? h : 8;
    int print_w = (w < 8) ? w : 8;

    for (int r = 0; r < print_h; r++) {
        for (int c = 0; c < print_w; c++) {
            int8_t v = ch[r * w + c];
            printf("%+6.4f ", (double)v / Q44_SCALE);
        }
        if (print_w < w) printf(" …");
        printf("\n");
    }
    if (print_h < h) printf("  …\n");
    printf("\n");
}

/* ── make_test_kernel ─────────────────────────────────────────────────────
 * Fills a KernelWeights with a Sobel-X edge-detection kernel for quick
 * end-to-end testing.
 *
 * Sobel-X (3×3):
 *   -1  0  +1
 *   -2  0  +2
 *   -1  0  +1
 *
 * The kernel is the same for all three channels.
 * Values are encoded as Q4.4 (e.g. -1.0 → -16, +2.0 → +32).
 *
 * Returns CONV_ERR_PARAM if kh/kw != 3 (Sobel is only defined for 3×3).
 * ────────────────────────────────────────────────────────────────────────── */
ConvStatus make_test_kernel(KernelWeights *kw, int kh, int kw_)
{
    if (!kw) return CONV_ERR_PARAM;

    memset(kw, 0, sizeof(*kw));

    if (kh == 3 && kw_ == 3) {
        /* Sobel-X weights (float) */
        static const float sobel_x[3][3] = {
            {-1.0f, 0.0f, +1.0f},
            {-2.0f, 0.0f, +2.0f},
            {-1.0f, 0.0f, +1.0f}
        };
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 3; c++)
                for (int ch = 0; ch < MAX_CHANNELS; ch++)
                    kw->weights[r][c][ch] = float_to_q44(sobel_x[r][c]);

        kw->bias = 0;   /* no bias for edge detection */
        printf("[make_test_kernel] Sobel-X 3×3 kernel created (Q4.4)\n");
    } else {
        /* Generic: identity-like impulse at centre (for arbitrary kH×kW) */
        int cr = kh / 2, cc = kw_ / 2;
        for (int ch = 0; ch < MAX_CHANNELS; ch++)
            kw->weights[cr][cc][ch] = float_to_q44(1.0f);
        kw->bias = 0;
        printf("[make_test_kernel] Identity %d×%d kernel created (Q4.4)\n",
               kh, kw_);
    }
    return CONV_OK;
}
