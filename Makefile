# ─── Makefile ───────────────────────────────────────────────────────────────
# Builds the FPGA convolution host driver.
#
# Requirements:
#   • GCC or Clang (C11)
#   • stb_image.h in the same directory
#     (download: https://github.com/nothings/stb/blob/master/stb_image.h)
#
# Targets:
#   make            → release build  (fpga_conv)
#   make debug      → debug build    (fpga_conv_dbg)
#   make clean      → remove build artefacts
#
# Usage after build:
#   ./fpga_conv photo.png --dry-run --ksize 3 --pad 1 --out payload.bin
# ─────────────────────────────────────────────────────────────────────────────

CC      := gcc
TARGET  := fpga_conv
DBG_TGT := fpga_conv_dbg

SRCS    := main.c image_loader.c channel_extract.c quantize.c \
           pack.c send.c utils.c

OBJS    := $(SRCS:.c=.o)
DBG_OBJS:= $(SRCS:.c=.dbg.o)

# ── Flags ───────────────────────────────────────────────────────────────── #
COMMON_FLAGS := -std=c11 -Wall -Wextra -Wpedantic \
                -D_POSIX_C_SOURCE=200809L \
                -I.

REL_FLAGS    := $(COMMON_FLAGS) -O2 -DNDEBUG
DBG_FLAGS    := $(COMMON_FLAGS) -O0 -g3 -fsanitize=address,undefined \
                -fno-omit-frame-pointer

LIBS    := -lm

# ── Default: release ────────────────────────────────────────────────────── #
.PHONY: all debug clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(REL_FLAGS) $^ -o $@ $(LIBS)
	@echo "Built: $@"

%.o: %.c fpga_conv.h
	$(CC) $(REL_FLAGS) -c $< -o $@

# ── Debug ────────────────────────────────────────────────────────────────── #
debug: $(DBG_TGT)

$(DBG_TGT): $(DBG_OBJS)
	$(CC) $(DBG_FLAGS) $^ -o $@ $(LIBS)
	@echo "Built: $@"

%.dbg.o: %.c fpga_conv.h
	$(CC) $(DBG_FLAGS) -c $< -o $@

# ── Clean ────────────────────────────────────────────────────────────────── #
clean:
	$(RM) $(OBJS) $(DBG_OBJS) $(TARGET) $(DBG_TGT)
	@echo "Cleaned."
