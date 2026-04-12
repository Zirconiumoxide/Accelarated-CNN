/*
 * pack.c
 * ------
 * Serialises the convolution config, kernel weights and quantised image
 * into a flat binary buffer ready to be streamed to the FPGA over AXI/UART.
 *
 * Binary layout (byte-exact, no padding):
 * ┌──────────────────────┬─────────────────────┬───────────────────────────┐
 * │   ConvConfig         │   KernelWeights      │   Image pixels            │
 * │   (struct, packed)   │   (struct, packed)   │   channel-first (NCHW)    │
 * │   ~10 bytes          │   kH×kW×C + 1 bytes  │   H × W × 3 bytes        │
 * └──────────────────────┴─────────────────────┴───────────────────────────┘
 *
 * Image pixel order (NCHW — channel-first):
 *   All R pixels (row-major) → all G pixels → all B pixels
 *   Index: ch * H * W + row * W + col
 *
 * Why NCHW?
 *   Hardware typically streams one full feature map plane before the next,
 *   matching the way BRAM banks are addressed in the Verilog RTL.
 *
 * The same buffer pointer is returned in BinaryPayload::buf.  The caller
 * must call free_binary_payload() when done.
 */

#include "fpga_conv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Magic bytes for sanity-checking on the FPGA side */
#define PAYLOAD_MAGIC_0  0xCA
#define PAYLOAD_MAGIC_1  0xFE
#define PAYLOAD_MAGIC_2  0xF0
#define PAYLOAD_MAGIC_3  0x0D

/* ── pack_binary ─────────────────────────────────────────────────────────
 * Assembles the flat binary payload.
 *
 * Layout inside buf:
 *   [0..3]              4-byte magic header (0xCAFEF00D, big-endian)
 *   [4..7]              uint32_t  total payload length (excl. magic+length)
 *   [8..8+cfg-1]        ConvConfig (packed struct)
 *   [8+cfg..+kw-1]      KernelWeights (kH×kW×3 + 1 bias, all int8_t)
 *   [8+cfg+kw..end]     Image pixels NCHW int8_t
 *
 * Parameters:
 *   img  — quantised image
 *   cfg  — convolution configuration
 *   kw   — kernel weight block
 *   out  — populated with buf pointer and byte counts
 * ────────────────────────────────────────────────────────────────────────── */
ConvStatus pack_binary(const QuantImage    *img,
                       const ConvConfig    *cfg,
                       const KernelWeights *kw,
                       BinaryPayload       *out)
{
    if (!img || !cfg || !kw || !out) {
        fprintf(stderr, "[pack_binary] NULL argument\n");
        return CONV_ERR_PARAM;
    }
    if (cfg->kernel_h > MAX_KERNEL_SIZE || cfg->kernel_w > MAX_KERNEL_SIZE) {
        fprintf(stderr, "[pack_binary] kernel %ux%u exceeds MAX_KERNEL_SIZE %d\n",
                cfg->kernel_h, cfg->kernel_w, MAX_KERNEL_SIZE);
        return CONV_ERR_PARAM;
    }

    const int npix         = img->width * img->height;
    const size_t kw_bytes  = (size_t)cfg->kernel_h * cfg->kernel_w
                             * MAX_CHANNELS + 1 /* bias */;

    out->config_bytes = sizeof(ConvConfig);
    out->kernel_bytes = kw_bytes;
    out->image_bytes  = (size_t)npix * 3;   /* 3 channels × npix */

    /* Header: 4 magic + 4 length field */
    const size_t header_bytes = 4 + sizeof(uint32_t);
    const size_t total = header_bytes
                       + out->config_bytes
                       + out->kernel_bytes
                       + out->image_bytes;

    out->buf = (uint8_t *)malloc(total);
    if (!out->buf) {
        fprintf(stderr, "[pack_binary] malloc failed (%zu bytes)\n", total);
        return CONV_ERR_ALLOC;
    }

    uint8_t *p = out->buf;

    /* ── 1. Magic header ─────────────────────────────────────── */
    *p++ = PAYLOAD_MAGIC_0;
    *p++ = PAYLOAD_MAGIC_1;
    *p++ = PAYLOAD_MAGIC_2;
    *p++ = PAYLOAD_MAGIC_3;

    /* ── 2. Payload length (big-endian uint32) ───────────────── */
    uint32_t payload_len = (uint32_t)(total - header_bytes);
    *p++ = (payload_len >> 24) & 0xFF;
    *p++ = (payload_len >> 16) & 0xFF;
    *p++ = (payload_len >>  8) & 0xFF;
    *p++ = (payload_len      ) & 0xFF;

    /* ── 3. ConvConfig ───────────────────────────────────────── */
    memcpy(p, cfg, sizeof(ConvConfig));
    p += sizeof(ConvConfig);

    /* ── 4. KernelWeights (only the used kH×kW entries + bias) ─ */
    for (int r = 0; r < cfg->kernel_h; r++) {
        for (int c = 0; c < cfg->kernel_w; c++) {
            for (int ch = 0; ch < MAX_CHANNELS; ch++) {
                *p++ = (uint8_t)kw->weights[r][c][ch];
            }
        }
    }
    *p++ = (uint8_t)kw->bias;

    /* ── 5. Image pixels — NCHW layout ──────────────────────── */
    /* Channel 0 (R) */
    memcpy(p, img->r, (size_t)npix * sizeof(int8_t));
    p += npix;

    /* Channel 1 (G) */
    memcpy(p, img->g, (size_t)npix * sizeof(int8_t));
    p += npix;

    /* Channel 2 (B) */
    memcpy(p, img->b, (size_t)npix * sizeof(int8_t));
    p += npix;

    printf("[pack_binary] Payload assembled: %zu bytes total\n", total);
    printf("  magic+len  : %zu bytes\n", header_bytes);
    printf("  ConvConfig : %zu bytes\n", out->config_bytes);
    printf("  KernelWts  : %zu bytes  (%ux%u kernel, %d ch, 1 bias)\n",
           out->kernel_bytes, cfg->kernel_h, cfg->kernel_w, MAX_CHANNELS);
    printf("  Image(NCHW): %zu bytes  (%d×%d × 3 ch × 1 byte)\n",
           out->image_bytes, img->width, img->height);

    return CONV_OK;
}

/* ── write_binary_file ───────────────────────────────────────────────────
 * Dumps the binary payload to disk (useful for offline inspection or
 * loading into a simulation testbench).
 * ────────────────────────────────────────────────────────────────────────── */
ConvStatus write_binary_file(const BinaryPayload *pl, const char *path)
{
    if (!pl || !path || !pl->buf) {
        fprintf(stderr, "[write_binary_file] NULL argument\n");
        return CONV_ERR_PARAM;
    }

    const size_t total = 8    /* magic + length */
                       + pl->config_bytes
                       + pl->kernel_bytes
                       + pl->image_bytes;

    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "[write_binary_file] cannot open '%s'\n", path);
        return CONV_ERR_FILE;
    }

    size_t written = fwrite(pl->buf, 1, total, f);
    fclose(f);

    if (written != total) {
        fprintf(stderr, "[write_binary_file] short write: %zu/%zu bytes\n",
                written, total);
        return CONV_ERR_IO;
    }

    printf("[write_binary_file] Wrote %zu bytes → '%s'\n", total, path);
    return CONV_OK;
}

/* ── free_binary_payload ────────────────────────────────────────────────── */
void free_binary_payload(BinaryPayload *pl)
{
    if (pl && pl->buf) {
        free(pl->buf);
        pl->buf          = NULL;
        pl->config_bytes = 0;
        pl->kernel_bytes = 0;
        pl->image_bytes  = 0;
    }
}
