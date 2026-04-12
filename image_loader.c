/*
 * image_loader.c
 * --------------
 * Loads PNG, BMP, JPEG (and other stb_image formats) from disk.
 * Always returns a 3-channel (RGB) image regardless of source format.
 *
 * Requires stb_image.h in the same directory.
 * Download: https://github.com/nothings/stb/blob/master/stb_image.h
 */

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include "fpga_conv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── load_image ────────────────────────────────────────────────────────────
 * Loads an image file into a RawImage struct.
 *
 * Parameters:
 *   path  — file path to PNG / BMP / JPG / etc.
 *   out   — caller-supplied struct; populated on success
 *
 * Returns:
 *   CONV_OK        on success
 *   CONV_ERR_FILE  if the file cannot be opened or decoded
 *   CONV_ERR_PARAM if path or out is NULL
 *
 * Notes:
 *   • Always requests 3 channels (RGB).  Grayscale images are promoted.
 *     RGBA images have the alpha channel stripped.
 *   • out->data is heap-allocated via stb_image; free with free_raw_image().
 *   • Validates that image dimensions are within MAX_IMG_W × MAX_IMG_H.
 * ────────────────────────────────────────────────────────────────────────── */
ConvStatus load_image(const char *path, RawImage *out)
{
    if (!path || !out) {
        fprintf(stderr, "[load_image] NULL argument\n");
        return CONV_ERR_PARAM;
    }

    int w, h, orig_channels;

    /* stbi_load forces 3 output channels (RGB).
     * orig_channels tells us what was in the file (informational). */
    unsigned char *data = stbi_load(path, &w, &h, &orig_channels,
                                    3 /* desired_channels = RGB */);
    if (!data) {
        fprintf(stderr, "[load_image] stbi_load failed: %s\n  file: %s\n",
                stbi_failure_reason(), path);
        return CONV_ERR_FILE;
    }

    if (w <= 0 || h <= 0 || w > MAX_IMG_W || h > MAX_IMG_H) {
        fprintf(stderr, "[load_image] image dimensions %dx%d out of range "
                "(max %dx%d)\n", w, h, MAX_IMG_W, MAX_IMG_H);
        stbi_image_free(data);
        return CONV_ERR_PARAM;
    }

    out->width    = w;
    out->height   = h;
    out->channels = 3;       /* always RGB after stbi_load with desired=3 */
    out->data     = data;    /* stbi heap-allocated; freed by free_raw_image */

    printf("[load_image] Loaded '%s'  %d×%d  orig_channels=%d → 3 (RGB)\n",
           path, w, h, orig_channels);
    return CONV_OK;
}

/* ── free_raw_image ─────────────────────────────────────────────────────── */
void free_raw_image(RawImage *img)
{
    if (img && img->data) {
        stbi_image_free(img->data);   /* must use stbi's free, not free() */
        img->data     = NULL;
        img->width    = 0;
        img->height   = 0;
        img->channels = 0;
    }
}
