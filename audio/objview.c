#include "objview.h"

#include <string.h>

#define IEC_EAC3 21
#define IEC_MAX_PAYLOAD (24576 - 8)

void objview_init(struct objview *v, int iec)
{
    memset(v, 0, sizeof(*v));
    v->iec = iec;
    v->gap = ~0u >> 1;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i << 8;
        for (int k = 0; k < 8; k++) c = c << 1 ^ (c & 0x8000 ? 0x8005 : 0);
        v->crc[i] = (uint16_t)c;
    }
}

/* TS 102 366 6.10.1: x^16 + x^15 + x^2 + 1 over the frame after its sync word comes to 0 */
static int crc_ok(const struct objview *v, const uint8_t *f, uint32_t fs)
{
    uint32_t c = 0;
    for (uint32_t i = 2; i < fs; i++) c = (c << 8 & 0xffff) ^ v->crc[(c >> 8) ^ f[i]];
    return c == 0;
}

/* collects an independent frame and the dependent ones after it; the unit before goes on when the next independent frame comes */
static void stage(struct objview *v, const uint8_t *f, uint32_t fs, uint32_t type)
{
    if (type == 0) {
        if (v->au_n && v->au_n <= OBJVIEW_AU)
            v->au_fn(v->au_ctx, v->au, v->au_n, v->sc.joc && v->sc.count > v->sc.joc ? v->sc.count - v->sc.joc : 0);
        v->au_n = 0;
    } else if (!v->au_n || v->au_n > OBJVIEW_AU) return;
    if (v->au_n + fs > OBJVIEW_AU) { v->au_n = OBJVIEW_AU + 1; return; }
    memcpy(v->au + v->au_n, f, fs);
    v->au_n += fs;
}

void objview_au_sink(struct objview *v, objview_au_fn fn, void *ctx)
{
    v->au_fn = fn;
    v->au_ctx = ctx;
    v->au_n = 0;
}

/* bytes used at k; 0 when more are needed */
static uint32_t step(struct objview *v, uint32_t k)
{
    const uint8_t *f = v->buf + k;
    uint32_t left = v->n - k;
    if (f[0] != 0x0B) {
        const uint8_t *p = memchr(f, 0x0B, left);
        uint32_t s = p ? (uint32_t)(p - f) : left;
        v->gap += s;
        return s;
    }
    if (left < 6) return 0;
    uint32_t fs = (((uint32_t)(f[2] & 7) << 8 | f[3]) + 1) * 2, bsid = f[5] >> 3;
    if (f[1] != 0x77 || bsid < 11 || bsid > 16) { v->gap++; return 1; }
    if (fs > left) return 0;
    /* a frame at most an A/V sync header after a good one needs no CRC; after more, the CRC proves the sync */
    if (v->gap > OBJVIEW_GAP && !crc_ok(v, f, fs)) { v->bad++; v->gap++; return 1; }
    v->gap = 0;
    v->frames++;
    /* programme 0: independent substream 0 and the dependent substreams after it (TS 103 420 8.2) */
    uint32_t type = f[2] >> 6;
    if (type == 0) v->prog0 = (f[2] >> 3 & 7) == 0;
    if ((type == 0 || type == 1) && v->prog0) {
        if (oamd_parse_eac3(f, fs, &v->sc) > 0) {
            v->md_frames++;
            v->got = 1;
        }
        if (v->au_fn) stage(v, f, fs, type);
    }
    return fs;
}

static void frames(struct objview *v)
{
    uint32_t k = 0, c;
    while (k < v->n && (c = step(v, k))) k += c;
    memmove(v->buf, v->buf + k, v->n - k);
    v->n -= k;
    if (v->n >= OBJVIEW_BUF - 1) v->n = 0;
}

/* IEC 61937: find the next E-AC-3 burst's preamble (LE words Pa Pb Pc Pd); bytes used */
static uint32_t iec_header(struct objview *v, const uint8_t *d, uint32_t len)
{
    static const uint8_t pre[4] = { 0x72, 0xF8, 0x1F, 0x4E };
    const uint8_t *s = d;
    if (!v->hn) {
        const uint8_t *p = memchr(d, pre[0], len);
        if (!p) return len;
        len -= (uint32_t)(p - d);
        d = p;
    }
    while (len && v->hn < 8) {
        uint8_t c = *d++;
        len--;
        if (v->hn < 4 && c != pre[v->hn]) {
            v->hn = c == pre[0];
            v->hdr[0] = c;
            if (!v->hn) break;
            continue;
        }
        v->hdr[v->hn++] = c;
    }
    if (v->hn == 8) {
        uint32_t pd = (uint32_t)v->hdr[6] | (uint32_t)v->hdr[7] << 8;
        v->hn = 0;
        v->odd = 0;
        /* E-AC-3's length code counts bytes (IEC 61937-3) */
        if ((v->hdr[4] & 0x1f) == IEC_EAC3) v->need = pd && pd <= IEC_MAX_PAYLOAD ? (pd + 1) & ~1u : IEC_MAX_PAYLOAD;
    }
    return (uint32_t)(d - s);
}

int objview_feed(struct objview *v, const void *data, uint32_t len, uint64_t now_ms)
{
    const uint8_t *d = data;
    while (len) {
        if (v->iec && !v->need) {
            uint32_t c = iec_header(v, d, len);
            d += c;
            len -= c;
            continue;
        }
        uint32_t room = OBJVIEW_BUF - 1 - v->n, take = len < room ? len : room;
        if (!v->iec) {
            memcpy(v->buf + v->n, d, take);
            v->n += take;
        } else {
            if (take > v->need) take = v->need;
            for (uint32_t i = 0; i < take; i++) {
                if (!v->odd) v->carry = d[i];
                else { v->buf[v->n++] = d[i]; v->buf[v->n++] = v->carry; }
                v->odd ^= 1;
            }
            v->need -= take;
        }
        d += take;
        len -= take;
        frames(v);
    }
    if (v->got) { v->got = 0; v->fresh = 1; v->md_ms = now_ms; }
    if (v->fresh && now_ms - v->pub_ms >= OBJVIEW_MS) {
        v->fresh = 0;
        v->pub_ms = now_ms;
        v->shown = v->sc.n > 0;
        return 1;
    }
    if (v->shown && now_ms - v->md_ms >= OBJVIEW_GONE) {
        v->shown = 0;
        v->sc.n = 0;
        v->sc.valid = 0;
        v->pub_ms = now_ms;
        return 1;
    }
    return 0;
}
