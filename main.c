/*
 * main.c
 * ------
 * Host-side driver for the FPGA convolution pipeline.
 *
 * Usage:
 *   fpga_conv <image_path> [options]
 *
 * Options:
 *   --uart   <device>    Serial port  (default: /dev/ttyUSB0)
 *   --baud   <rate>      Baud rate    (default: 115200)
 *   --ksize  <N>         Kernel size  (default: 3  → 3×3)
 *   --stride <N>         Stride       (default: 1)
 *   --pad    <N>         Zero-padding (default: 0)
 *   --relu               Enable ReLU  (default: off)
 *   --out    <file.bin>  Save binary payload to file (optional)
 *   --dry-run            Pack & save but do not open UART
 *   --help               Show this message
 *
 * Example:
 *   fpga_conv photo.png --uart /dev/ttyUSB0 --baud 921600 \
 *             --ksize 3 --stride 1 --pad 1 --relu --out payload.bin
 */

#include "fpga_conv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── defaults ──────────────────────────────────────────────────────────── */
#define DEFAULT_UART    "/dev/ttyUSB0"
#define DEFAULT_BAUD    115200
#define DEFAULT_KSIZE   3
#define DEFAULT_STRIDE  1
#define DEFAULT_PAD     0

/* ── print_usage ──────────────────────────────────────────────────────── */
static void print_usage(const char *prog)
{
    printf("Usage: %s <image_path> [options]\n\n", prog);
    printf("Options:\n");
    printf("  --uart   <device>   Serial device    (default: %s)\n",
           DEFAULT_UART);
    printf("  --baud   <rate>     Baud rate        (default: %d)\n",
           DEFAULT_BAUD);
    printf("  --ksize  <N>        Kernel size N×N  (default: %d, max: %d)\n",
           DEFAULT_KSIZE, MAX_KERNEL_SIZE);
    printf("  --stride <N>        Stride           (default: %d)\n",
           DEFAULT_STRIDE);
    printf("  --pad    <N>        Zero-padding     (default: %d)\n",
           DEFAULT_PAD);
    printf("  --relu              Enable ReLU after convolution\n");
    printf("  --out    <file>     Write binary payload to file\n");
    printf("  --dry-run           Pack + save only; skip UART send\n");
    printf("  --help              Show this message\n\n");
    printf("Example:\n");
    printf("  %s photo.png --uart /dev/ttyUSB0 --baud 921600 \\\n", prog);
    printf("             --ksize 3 --stride 1 --pad 1 --relu "
           "--out payload.bin\n");
}

/* ── parse_args ───────────────────────────────────────────────────────── */
typedef struct {
    const char *image_path;
    const char *uart_dev;
    const char *out_file;
    int         baud;
    int         ksize;
    int         stride;
    int         pad;
    int         use_relu;
    int         dry_run;
} Args;

static int parse_args(int argc, char **argv, Args *a)
{
    if (argc < 2) return -1;

    /* defaults */
    a->image_path = argv[1];
    a->uart_dev   = DEFAULT_UART;
    a->out_file   = NULL;
    a->baud       = DEFAULT_BAUD;
    a->ksize      = DEFAULT_KSIZE;
    a->stride     = DEFAULT_STRIDE;
    a->pad        = DEFAULT_PAD;
    a->use_relu   = 0;
    a->dry_run    = 0;

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0) {
            return -1;
        } else if (strcmp(argv[i], "--uart") == 0 && i+1 < argc) {
            a->uart_dev = argv[++i];
        } else if (strcmp(argv[i], "--baud") == 0 && i+1 < argc) {
            a->baud = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--ksize") == 0 && i+1 < argc) {
            a->ksize = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--stride") == 0 && i+1 < argc) {
            a->stride = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--pad") == 0 && i+1 < argc) {
            a->pad = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--relu") == 0) {
            a->use_relu = 1;
        } else if (strcmp(argv[i], "--out") == 0 && i+1 < argc) {
            a->out_file = argv[++i];
        } else if (strcmp(argv[i], "--dry-run") == 0) {
            a->dry_run = 1;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            return -1;
        }
    }

    /* Validate */
    if (a->ksize < 1 || a->ksize > MAX_KERNEL_SIZE || (a->ksize % 2 == 0)) {
        fprintf(stderr, "ksize must be an odd integer in [1, %d]\n",
                MAX_KERNEL_SIZE);
        return -1;
    }
    if (a->stride < 1) {
        fprintf(stderr, "stride must be >= 1\n");
        return -1;
    }
    if (a->pad < 0) {
        fprintf(stderr, "pad must be >= 0\n");
        return -1;
    }
    return 0;
}

/* ── compute_output_size ──────────────────────────────────────────────── */
static void compute_output_size(const ConvConfig *c, int *oh, int *ow)
{
    *oh = (c->input_h + 2*c->pad_h - c->kernel_h) / c->stride_h + 1;
    *ow = (c->input_w + 2*c->pad_w - c->kernel_w) / c->stride_w + 1;
}

/* ── main ─────────────────────────────────────────────────────────────── */
int main(int argc, char **argv)
{
    Args args;
    if (parse_args(argc, argv, &args) != 0) {
        print_usage(argv[0]);
        return EXIT_FAILURE;
    }

    printf("\n══════════════════════════════════════════════════════\n");
    printf("  FPGA Convolution Host Driver\n");
    printf("══════════════════════════════════════════════════════\n\n");

    ConvStatus  status;
    RawImage    raw   = {0};
    ChannelPlanes cp  = {0};
    QuantImage  qi    = {0};
    KernelWeights kw  = {0};
    BinaryPayload pl  = {0};

    /* ── Stage 1: Load image ──────────────────────────────────── */
    printf("── Stage 1: Load image ──────────────────────────────\n");
    status = load_image(args.image_path, &raw);
    if (status != CONV_OK) goto cleanup;

    /* ── Stage 2: Extract channels ───────────────────────────── */
    printf("\n── Stage 2: Extract RGB channels ────────────────────\n");
    status = extract_channels(&raw, &cp);
    if (status != CONV_OK) goto cleanup;

    /* No longer need raw byte buffer */
    free_raw_image(&raw);

    /* ── Stage 3: Quantise to Q4.4 ───────────────────────────── */
    printf("\n── Stage 3: Quantise to Q4.4 ────────────────────────\n");
    status = quantize_q44(&cp, &qi);
    if (status != CONV_OK) goto cleanup;

    /* Optionally dump a corner of the R-channel for visual check */
    dump_q44_channel(qi.r, qi.width, qi.height, "R (first 8×8)");

    /* ── Stage 4: Build config + test kernel ─────────────────── */
    printf("── Stage 4: Build ConvConfig + kernel ───────────────\n");

    ConvConfig cfg = {
        .kernel_h    = (uint8_t)args.ksize,
        .kernel_w    = (uint8_t)args.ksize,
        .stride_h    = (uint8_t)args.stride,
        .stride_w    = (uint8_t)args.stride,
        .pad_h       = (uint8_t)args.pad,
        .pad_w       = (uint8_t)args.pad,
        .input_h     = (uint16_t)qi.height,
        .input_w     = (uint16_t)qi.width,
        .in_channels = 3,
        .use_relu    = (uint8_t)args.use_relu
    };

    print_config(&cfg);

    status = make_test_kernel(&kw, args.ksize, args.ksize);
    if (status != CONV_OK) goto cleanup;

    print_kernel(&kw, args.ksize, args.ksize);

    /* ── Stage 5: Pack binary payload ────────────────────────── */
    printf("\n── Stage 5: Pack binary payload ─────────────────────\n");
    status = pack_binary(&qi, &cfg, &kw, &pl);
    if (status != CONV_OK) goto cleanup;

    free_quant_image(&qi);   /* image data now inside pl.buf */
    free_channel_planes(&cp);

    /* ── Stage 6: Write to file (optional) ───────────────────── */
    if (args.out_file) {
        printf("\n── Stage 6: Write binary file ───────────────────────\n");
        status = write_binary_file(&pl, args.out_file);
        if (status != CONV_OK) goto cleanup;
    }

    /* ── Stage 7: Send to FPGA (unless --dry-run) ────────────── */
    if (!args.dry_run) {
        printf("\n── Stage 7: Send to FPGA ────────────────────────────\n");
        status = send_to_fpga(&pl, args.uart_dev, args.baud);
        if (status != CONV_OK) goto cleanup;

        /* ── Stage 8: Receive feature map ────────────────────── */
        printf("\n── Stage 8: Receive feature map ─────────────────────\n");
        int out_h, out_w;
        compute_output_size(&cfg, &out_h, &out_w);
        size_t result_bytes = (size_t)out_h * out_w;  /* 1 output channel */

        int8_t *result = (int8_t *)malloc(result_bytes);
        if (!result) {
            fprintf(stderr, "malloc failed for result buffer\n");
            status = CONV_ERR_ALLOC;
            goto cleanup;
        }

        status = recv_feature_map(args.uart_dev, args.baud,
                                  result, result_bytes);
        if (status == CONV_OK) {
            printf("[main] Output feature map: %d×%d\n", out_h, out_w);
            dump_q44_channel(result, out_w, out_h, "Output (first 8×8)");
        }
        free(result);
    } else {
        printf("\n[dry-run] Skipping UART send.\n");
    }

cleanup:
    free_raw_image(&raw);
    free_channel_planes(&cp);
    free_quant_image(&qi);
    free_binary_payload(&pl);

    if (status == CONV_OK) {
        printf("\n✓ Done.\n\n");
        return EXIT_SUCCESS;
    } else {
        fprintf(stderr, "\n✗ Failed with status %d\n\n", status);
        return EXIT_FAILURE;
    }
}
