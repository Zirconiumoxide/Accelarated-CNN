/*
 * send.c
 * ------
 * Streams the binary payload to the FPGA over a UART/serial link and
 * receives the output feature map back.
 *
 * Protocol (host ↔ FPGA):
 *   1.  Host sends  SYNC byte  (0xAA) and waits for ACK (0x55).
 *   2.  Host sends  payload in CHUNK_SIZE byte bursts.
 *   3.  After every chunk the host waits for a FLOW_ACK (0x06) from FPGA.
 *   4.  After the last chunk, host sends END byte (0xFF) and waits
 *       for DONE (0x0D) from the FPGA.
 *   5.  FPGA streams back the output feature map (int8_t, NCHW) byte by byte.
 *   6.  Host reads expected_bytes then verifies a trailing DONE (0x0D).
 *
 * POSIX termios is used for serial configuration.
 * Compile with -D_POSIX_C_SOURCE=200809L on Linux.
 *
 * Swapping in AXI-Lite / PCIe:
 *   Replace open_serial() / close_serial() / serial_write() /
 *   serial_read_byte() with the appropriate driver calls.  The
 *   protocol loop in send_to_fpga() is transport-agnostic.
 */

#include "fpga_conv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

/* ── Platform detection ──────────────────────────────────────────────────── */
#ifdef _WIN32
  #include <windows.h>
  typedef HANDLE SerialHandle;
  #define INVALID_SERIAL  INVALID_HANDLE_VALUE
#else
  #include <fcntl.h>
  #include <termios.h>
  #include <unistd.h>
  typedef int SerialHandle;
  #define INVALID_SERIAL  (-1)
#endif

/* ── Protocol constants ──────────────────────────────────────────────────── */
#define PROTO_SYNC      0xAA
#define PROTO_ACK       0x55
#define PROTO_FLOW_ACK  0x06
#define PROTO_END       0xFF
#define PROTO_DONE      0x0D

#define CHUNK_SIZE      256      /* bytes between flow-control ACKs */
#define ACK_TIMEOUT_MS  2000     /* ms to wait for FPGA ACK         */

/* ── Internal helpers ─────────────────────────────────────────────────────── */

#ifndef _WIN32
/* Map baud rate integer → B* constant */
static speed_t baud_to_speed(int baud)
{
    switch (baud) {
        case 9600:   return B9600;
        case 19200:  return B19200;
        case 38400:  return B38400;
        case 57600:  return B57600;
        case 115200: return B115200;
        case 230400: return B230400;
        case 460800: return B460800;
        case 921600: return B921600;
        default:
            fprintf(stderr, "[send] unknown baud %d, defaulting to 115200\n",
                    baud);
            return B115200;
    }
}
#endif

static SerialHandle open_serial(const char *dev, int baud)
{
#ifdef _WIN32
    SerialHandle h = CreateFileA(dev, GENERIC_READ | GENERIC_WRITE,
                                 0, NULL, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_SERIAL) {
        fprintf(stderr, "[open_serial] CreateFile failed: %lu\n",
                GetLastError());
        return INVALID_SERIAL;
    }
    DCB dcb = {0};
    dcb.DCBlength = sizeof(dcb);
    GetCommState(h, &dcb);
    dcb.BaudRate = baud;
    dcb.ByteSize = 8;
    dcb.Parity   = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    SetCommState(h, &dcb);

    COMMTIMEOUTS to = {0};
    to.ReadTotalTimeoutConstant   = ACK_TIMEOUT_MS;
    to.WriteTotalTimeoutConstant  = ACK_TIMEOUT_MS;
    SetCommTimeouts(h, &to);
    return h;
#else
    int fd = open(dev, O_RDWR | O_NOCTTY | O_SYNC);
    if (fd == INVALID_SERIAL) {
        fprintf(stderr, "[open_serial] open('%s') failed: %s\n",
                dev, strerror(errno));
        return INVALID_SERIAL;
    }

    struct termios tty;
    memset(&tty, 0, sizeof(tty));
    if (tcgetattr(fd, &tty) != 0) {
        fprintf(stderr, "[open_serial] tcgetattr: %s\n", strerror(errno));
        close(fd);
        return INVALID_SERIAL;
    }

    speed_t spd = baud_to_speed(baud);
    cfsetispeed(&tty, spd);
    cfsetospeed(&tty, spd);

    tty.c_cflag = (tty.c_cflag & ~CSIZE) | CS8;  /* 8-bit chars      */
    tty.c_cflag |= (CLOCAL | CREAD);              /* ignore modem     */
    tty.c_cflag &= ~(PARENB | PARODD);            /* no parity        */
    tty.c_cflag &= ~CSTOPB;                       /* 1 stop bit       */
    tty.c_cflag &= ~CRTSCTS;                      /* no HW flow ctrl  */

    tty.c_iflag &= ~IGNBRK;
    tty.c_iflag &= ~(IXON | IXOFF | IXANY);      /* no SW flow ctrl  */
    tty.c_iflag &= ~(ICRNL | INLCR);

    tty.c_lflag = 0;                              /* raw mode         */
    tty.c_oflag = 0;

    /* Blocking read with 200 ms inter-character timeout */
    tty.c_cc[VMIN]  = 0;
    tty.c_cc[VTIME] = (ACK_TIMEOUT_MS / 100);    /* tenths of second */

    if (tcsetattr(fd, TCSANOW, &tty) != 0) {
        fprintf(stderr, "[open_serial] tcsetattr: %s\n", strerror(errno));
        close(fd);
        return INVALID_SERIAL;
    }
    tcflush(fd, TCIOFLUSH);
    return fd;
#endif
}

static void close_serial(SerialHandle h)
{
#ifdef _WIN32
    if (h != INVALID_SERIAL) CloseHandle(h);
#else
    if (h != INVALID_SERIAL) close(h);
#endif
}

static int serial_write(SerialHandle h, const uint8_t *buf, size_t len)
{
#ifdef _WIN32
    DWORD written;
    return WriteFile(h, buf, (DWORD)len, &written, NULL)
           ? (int)written : -1;
#else
    ssize_t w = write(h, buf, len);
    return (int)w;
#endif
}

static int serial_read_byte(SerialHandle h, uint8_t *out)
{
#ifdef _WIN32
    DWORD rd;
    return ReadFile(h, out, 1, &rd, NULL) ? (int)rd : -1;
#else
    ssize_t r = read(h, out, 1);
    return (int)r;
#endif
}

/* Wait for a specific byte; returns 0 on success, -1 on timeout/error */
static int wait_for_byte(SerialHandle h, uint8_t expected, const char *ctx)
{
    uint8_t b = 0;
    int r = serial_read_byte(h, &b);
    if (r != 1) {
        fprintf(stderr, "[%s] timeout waiting for 0x%02X\n", ctx, expected);
        return -1;
    }
    if (b != expected) {
        fprintf(stderr, "[%s] expected 0x%02X got 0x%02X\n",
                ctx, expected, b);
        return -1;
    }
    return 0;
}

/* ── send_to_fpga ────────────────────────────────────────────────────────
 * Opens uart_dev, performs the handshake/flow-control protocol, and
 * streams the entire payload to the FPGA.
 *
 * Parameters:
 *   pl        — packed binary payload (from pack_binary)
 *   uart_dev  — path to serial device  e.g. "/dev/ttyUSB0" or "COM3"
 *   baud      — baud rate             e.g. 115200
 * ────────────────────────────────────────────────────────────────────────── */
ConvStatus send_to_fpga(const BinaryPayload *pl,
                        const char          *uart_dev,
                        int                  baud)
{
    if (!pl || !uart_dev || !pl->buf) {
        fprintf(stderr, "[send_to_fpga] NULL argument\n");
        return CONV_ERR_PARAM;
    }

    const size_t total = 8
                       + pl->config_bytes
                       + pl->kernel_bytes
                       + pl->image_bytes;

    printf("[send_to_fpga] Opening '%s' @ %d baud\n", uart_dev, baud);

    SerialHandle h = open_serial(uart_dev, baud);
    if (h == INVALID_SERIAL)
        return CONV_ERR_UART;

    ConvStatus status = CONV_OK;

    /* ── Step 1: Synchronisation handshake ───────────────────── */
    uint8_t sync = PROTO_SYNC;
    if (serial_write(h, &sync, 1) != 1) {
        fprintf(stderr, "[send_to_fpga] SYNC write failed\n");
        status = CONV_ERR_UART; goto done;
    }
    printf("[send_to_fpga] SYNC sent, waiting for ACK…\n");
    if (wait_for_byte(h, PROTO_ACK, "send_to_fpga:ACK") != 0) {
        status = CONV_ERR_TIMEOUT; goto done;
    }
    printf("[send_to_fpga] ACK received. Beginning data transfer (%zu bytes)\n",
           total);

    /* ── Step 2: Chunked transfer with flow control ──────────── */
    const uint8_t *ptr  = pl->buf;
    size_t         left = total;
    size_t         sent = 0;

    while (left > 0) {
        size_t chunk = (left < CHUNK_SIZE) ? left : CHUNK_SIZE;

        int w = serial_write(h, ptr, chunk);
        if (w < 0 || (size_t)w != chunk) {
            fprintf(stderr, "[send_to_fpga] write error at offset %zu\n",
                    sent);
            status = CONV_ERR_UART; goto done;
        }

        ptr  += chunk;
        sent += chunk;
        left -= chunk;

        /* Print progress every 4 KB */
        if ((sent & 0xFFF) == 0 || left == 0)
            printf("\r[send_to_fpga] %zu / %zu bytes (%.1f%%)    ",
                   sent, total, 100.0 * sent / total);

        /* Wait for FLOW_ACK after each chunk (except the last,
         * where we wait for DONE after sending END below). */
        if (left > 0) {
            if (wait_for_byte(h, PROTO_FLOW_ACK,
                              "send_to_fpga:FLOW_ACK") != 0) {
                status = CONV_ERR_TIMEOUT; goto done;
            }
        }
    }
    printf("\n");

    /* ── Step 3: End-of-transfer marker ─────────────────────── */
    uint8_t end_byte = PROTO_END;
    serial_write(h, &end_byte, 1);

    printf("[send_to_fpga] END sent, waiting for DONE…\n");
    if (wait_for_byte(h, PROTO_DONE, "send_to_fpga:DONE") != 0) {
        status = CONV_ERR_TIMEOUT; goto done;
    }
    printf("[send_to_fpga] Transfer complete ✓\n");

done:
    close_serial(h);
    return status;
}

/* ── recv_feature_map ────────────────────────────────────────────────────
 * Reads the output feature map from the FPGA after convolution completes.
 *
 * Parameters:
 *   uart_dev      — same serial port as send_to_fpga
 *   baud          — same baud rate
 *   out_buf       — caller-allocated buffer of at least expected_bytes
 *   expected_bytes— H_out × W_out × 1 (or more output channels)
 * ────────────────────────────────────────────────────────────────────────── */
ConvStatus recv_feature_map(const char *uart_dev, int baud,
                            int8_t     *out_buf,
                            size_t      expected_bytes)
{
    if (!uart_dev || !out_buf || expected_bytes == 0) {
        fprintf(stderr, "[recv_feature_map] NULL/zero argument\n");
        return CONV_ERR_PARAM;
    }

    SerialHandle h = open_serial(uart_dev, baud);
    if (h == INVALID_SERIAL)
        return CONV_ERR_UART;

    ConvStatus status = CONV_OK;

    printf("[recv_feature_map] Receiving %zu bytes…\n", expected_bytes);

    for (size_t i = 0; i < expected_bytes; i++) {
        uint8_t b;
        int r = serial_read_byte(h, &b);
        if (r != 1) {
            fprintf(stderr, "[recv_feature_map] timeout at byte %zu\n", i);
            status = CONV_ERR_TIMEOUT;
            goto done;
        }
        out_buf[i] = (int8_t)b;
    }

    /* Verify trailing DONE byte */
    if (wait_for_byte(h, PROTO_DONE, "recv_feature_map:DONE") != 0) {
        status = CONV_ERR_TIMEOUT;
    } else {
        printf("[recv_feature_map] Feature map received ✓\n");
    }

done:
    close_serial(h);
    return status;
}
