#pragma once
/* TrueHD Atmos stream -> object positions for the object view: walks the access units an output writes (raw
 * TrueHD, or IEC 61937 MAT bursts) and parses each one's evolution frame for OAMD. No allocation, no locks. */
#include "oamd.h"

#define THDVIEW_BUF 16384

struct thdview {
    uint8_t buf[THDVIEW_BUF];
    uint32_t n;
    int iec, odd, synced, substreams, evo_on, got, fresh, shown;
    uint8_t carry, hdr[8];
    uint32_t hn, need, matpos;
    struct oamd_scene sc;
    uint64_t pub_ms, md_ms;
    uint32_t aus, md, bad;
    /* each whole access unit as it is walked (thdloud); runs inside thdview_feed, so it must not block */
    void (*au_fn)(void *ctx, const uint8_t *au, uint32_t len);
    void *au_ctx;
};

void thdview_init(struct thdview *v, int iec);
/* 1 when v->sc.obj / v->sc.n should be published now (same rules as objview_feed) */
int thdview_feed(struct thdview *v, const void *data, uint32_t len, uint64_t now_ms);
