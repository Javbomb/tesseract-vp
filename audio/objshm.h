#pragma once
/* The audio HAL's object-audio state, shared with the brain through one small file the HAL maps and the brain reads. */
#include <stdint.h>

#define TVP_OBJ_PATH "/data/vendor/audiohal/tvp_obj.bin"
#define TVP_OBJ_MAGIC 0x3150564fu
#define TVP_OBJ_MAX 16
#define TVP_BED_CH 8

enum { TVP_FMT_NONE, TVP_FMT_PCM, TVP_FMT_DDP, TVP_FMT_TRUEHD, TVP_FMT_DTSX };

/* x, y: -32767..32767 = -1 (left, back) .. +1 (right, front); z, size, gain: 0..65535 = 0..1 */
struct tvp_obj {
    uint16_t id;
    int16_t x, y;
    uint16_t z, size, gain;
};

/* seq is odd while the writer is inside; t_ms is CLOCK_MONOTONIC. bed: L C R LFE Lss Rss Lrs Rrs, 0..65535 */
struct tvp_obj_shm {
    uint32_t magic, seq;
    uint32_t fmt, n;
    uint64_t t_ms;
    char layout[8];
    uint16_t bed[TVP_BED_CH];
    struct tvp_obj objs[TVP_OBJ_MAX];
};
