/*
 * channel_extract.c
 * -----------------
 * Splits the interleaved RGBRGB… byte buffer from stb_image into three
 * separate, independent float planes normalised to the range [0.0, 1.0].
 *
 * Layout of RawImage::data (from stb_image, 3-channel):
 *   byte 0 = R[0,0], byte 1 = G[0,0], byte 2 = B[0,0],
 *   byte 3 = R[0,1], byte 4 = G[0,1], byte 5 = B[0,1], …
 *
 * Layout of ChannelPlanes::r/g/b (row-major):
 *   r[row * width + col]  — top-left origin
 */

#include "fpga_conv.h"
#include <stdlib.h>
#include <stdio.h>

/* ── extract_channels ───────────────────────────────────────────────────────
 * De-interleaves the raw RGB pixel buffer into three separate float planes.
 *
 * Parameters:
 *   src  — loaded RawImage (must have channels == 3)
 *   out  — caller-supplied ChannelPlanes; planes allocated here
 *
 * Returns:
 *   CONV_OK        on success
 *   CONV_ERR_PARAM if src/out is NULL or src->channels != 3
 *   CONV_ERR_ALLOC if malloc fails
 * ────────────────────────────────────────────────────────────────────────── */
ConvStatus extract_channels(const RawImage *src, ChannelPlanes *out)
{
    if (!src || !out) {
        fprintf(stderr, "[extract_channels] NULL argument\n");
        return CONV_ERR_PARAM;
    }
    if (src->channels != 3) {
        fprintf(stderr, "[extract_channels] expected 3-channel image, "
                "got %d\n", src->channels);
        return CONV_ERR_PARAM;
    }

    const int npix = src->width * src->height;

    out->width  = src->width;
    out->height = src->height;
    out->r = (float *)malloc(npix * sizeof(float));
    out->g = (float *)malloc(npix * sizeof(float));
    out->b = (float *)malloc(npix * sizeof(float));

    if (!out->r || !out->g || !out->b) {
        fprintf(stderr, "[extract_channels] malloc failed\n");
        free(out->r); free(out->g); free(out->b);
        out->r = out->g = out->b = NULL;
        return CONV_ERR_ALLOC;
    }

    /* Normalise uint8 [0,255] → float [0.0, 1.0] while de-interleaving. */
    const uint8_t *px = src->data;
    for (int i = 0; i < npix; i++) {
        out->r[i] = px[3*i + 0] / 255.0f;
        out->g[i] = px[3*i + 1] / 255.0f;
        out->b[i] = px[3*i + 2] / 255.0f;
    }

    printf("[extract_channels] %d×%d = %d pixels split into R/G/B float planes"
           "  (normalised to [0,1])\n", src->width, src->height, npix);
    return CONV_OK;
}

/* ── free_channel_planes ────────────────────────────────────────────────── */
void free_channel_planes(ChannelPlanes *cp)
{
    if (cp) {
        free(cp->r); cp->r = NULL;
        free(cp->g); cp->g = NULL;
        free(cp->b); cp->b = NULL;
        cp->width = cp->height = 0;
    }
}
