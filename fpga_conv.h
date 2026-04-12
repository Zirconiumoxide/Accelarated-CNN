/*
 * fpga_conv.h
 * -----------
 * Public API for the host-side FPGA convolution pipeline.
 *
 * Pipeline overview:
 *   load_image() → extract_channels() → quantize_q44() →
 *   pack_binary() → send_to_fpga()
 *
 * Fixed-point format  Q4.4  (8-bit signed):
 *   bits [7:4]  = integer part  (signed, range -8 … +7)
 *   bits [3:0]  = fractional part (resolution 1/16 = 0.0625)
 *   range       : -8.0 … +7.9375
 */

#ifndef FPGA_CONV_H
#define FPGA_CONV_H

#include <stdint.h>
#include <stddef.h>

/* ─── compile-time tunables ─────────────────────────────────── */
#define MAX_IMG_W        4096
#define MAX_IMG_H        4096
#define MAX_CHANNELS     3          /* RGB */
#define MAX_KERNEL_SIZE  7          /* supports up to 7×7 kernels  */
#define Q44_FRAC_BITS    4          /* fractional bits in Q4.4     */
#define Q44_SCALE        (1 << Q44_FRAC_BITS)   /* 16              */
#define Q44_MAX          127        /* signed 8-bit max            */
#define Q44_MIN         -128        /* signed 8-bit min            */

/* ─── error codes ───────────────────────────────────────────── */
typedef enum {
    CONV_OK            =  0,
    CONV_ERR_FILE      = -1,
    CONV_ERR_ALLOC     = -2,
    CONV_ERR_PARAM     = -3,
    CONV_ERR_IO        = -4,
    CONV_ERR_UART      = -5,
    CONV_ERR_TIMEOUT   = -6
} ConvStatus;

/* ─── image container ───────────────────────────────────────── */
typedef struct {
    int      width;
    int      height;
    int      channels;          /* always 3 after load_image()    */
    uint8_t *data;              /* interleaved RGBRGB… raw pixels  */
} RawImage;

/* ─── per-channel float plane ───────────────────────────────── */
typedef struct {
    int     width;
    int     height;
    float  *r;                  /* row-major, [row*width + col]   */
    float  *g;
    float  *b;
} ChannelPlanes;

/* ─── Q4.4 quantised image ──────────────────────────────────── */
typedef struct {
    int      width;
    int      height;
    int8_t  *r;                 /* Q4.4 fixed-point, row-major    */
    int8_t  *g;
    int8_t  *b;
} QuantImage;

/* ─── convolution configuration ─────────────────────────────── */
typedef struct {
    uint8_t  kernel_h;          /* kernel height (e.g. 3)         */
    uint8_t  kernel_w;          /* kernel width  (e.g. 3)         */
    uint8_t  stride_h;          /* vertical stride                */
    uint8_t  stride_w;          /* horizontal stride              */
    uint8_t  pad_h;             /* zero-padding rows              */
    uint8_t  pad_w;             /* zero-padding cols              */
    uint16_t input_h;           /* original image height          */
    uint16_t input_w;           /* original image width           */
    uint8_t  in_channels;       /* 3 for RGB                      */
    uint8_t  use_relu;          /* 1 = ReLU after conv, 0 = none  */
} ConvConfig;

/* ─── kernel weight block ───────────────────────────────────── */
typedef struct {
    int8_t weights[MAX_KERNEL_SIZE][MAX_KERNEL_SIZE][MAX_CHANNELS]; /* Q4.4 */
    int8_t bias;                /* Q4.4 bias term                 */
} KernelWeights;

/* ─── binary payload written to disk / streamed to FPGA ─────── */
typedef struct {
    size_t   config_bytes;      /* sizeof(ConvConfig)             */
    size_t   kernel_bytes;      /* sizeof(KernelWeights)          */
    size_t   image_bytes;       /* total quantised pixel bytes    */
    uint8_t *buf;               /* contiguous: config|kernel|img  */
} BinaryPayload;

/* ════════════════════════════════════════════════════════════
 *  Function declarations
 * ════════════════════════════════════════════════════════════ */

/* image_loader.c */
ConvStatus  load_image        (const char *path, RawImage *out);
void        free_raw_image    (RawImage *img);

/* channel_extract.c */
ConvStatus  extract_channels  (const RawImage *src, ChannelPlanes *out);
void        free_channel_planes(ChannelPlanes *cp);

/* quantize.c */
int8_t      float_to_q44      (float v);
float       q44_to_float      (int8_t v);
ConvStatus  quantize_q44      (const ChannelPlanes *src, QuantImage *out);
void        free_quant_image  (QuantImage *qi);

/* pack.c */
ConvStatus  pack_binary       (const QuantImage   *img,
                               const ConvConfig   *cfg,
                               const KernelWeights*kw,
                               BinaryPayload      *out);
ConvStatus  write_binary_file (const BinaryPayload *pl, const char *path);
void        free_binary_payload(BinaryPayload *pl);

/* send.c */
ConvStatus  send_to_fpga      (const BinaryPayload *pl,
                               const char          *uart_dev,
                               int                  baud);
ConvStatus  recv_feature_map  (const char *uart_dev, int baud,
                               int8_t *out_buf, size_t expected_bytes);

/* utils.c */
void        print_config      (const ConvConfig *cfg);
void        print_kernel      (const KernelWeights *kw, int kh, int kw_);
void        dump_q44_channel  (const int8_t *ch, int w, int h,
                               const char *name);
ConvStatus  make_test_kernel  (KernelWeights *kw, int kh, int kw_);

#endif /* FPGA_CONV_H */
