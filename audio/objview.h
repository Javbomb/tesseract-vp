#pragma once
/* DD+ Atmos stream -> object positions for the object view: frames the bytes an output writes (raw E-AC-3, or
 * IEC 61937 bursts), parses each frame's OAMD and says when to publish. No allocation, no locks, no syscalls. */
#include "oamd.h"

#define OBJVIEW_BUF 16384
#define OBJVIEW_MS 30     /* at most one publish per this many ms */
#define OBJVIEW_GONE 1000 /* no metadata for this long: publish no objects */
#define OBJVIEW_GAP 32    /* bytes between frames still taken as in step (tunneled writes' A/V sync headers) */
#define OBJVIEW_AU 16384  /* the largest access unit handed on: an independent frame and the dependent ones after it */

/* one complete access unit of programme 0, id0 = the OAMD object index of its first JOC object */
typedef void (*objview_au_fn)(void *ctx, const uint8_t *au, uint32_t len, unsigned id0);

struct objview {
    uint8_t buf[OBJVIEW_BUF];
    uint32_t n;
    int iec, odd, prog0, got, fresh, shown;
    uint8_t carry, hdr[8];
    uint32_t hn, need, gap;
    uint16_t crc[256];
    struct oamd_scene sc;
    uint64_t pub_ms, md_ms;
    uint32_t frames, md_frames, bad;
    objview_au_fn au_fn;
    void *au_ctx;
    uint32_t au_n;
    uint8_t au[OBJVIEW_AU];
};

void objview_init(struct objview *v, int iec);
/* 1 when v->sc.obj / v->sc.n should be published now */
int objview_feed(struct objview *v, const void *data, uint32_t len, uint64_t now_ms);
/* Access units go to fn as they complete (it runs inside objview_feed, so it must not block); NULL stops it. */
void objview_au_sink(struct objview *v, objview_au_fn fn, void *ctx);
