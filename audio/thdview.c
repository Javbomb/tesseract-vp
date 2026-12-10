#include "thdview.h"
#include "objview.h"

#include <string.h>

#define IEC_MAT 22
#define MAT_FRAME 61424
#define THD_SYNC 0xF8726FBAu
#define EVO_SAMPLES 1536 /* evolution frames come every 32 ms at 48 kHz */

void thdview_init(struct thdview *v, int iec)
{
    memset(v, 0, sizeof(*v));
    v->iec = iec;
}

struct rd { const uint8_t *p; uint32_t pos, end; };

static uint32_t bits(struct rd *r, unsigned n)
{
    uint32_t x = 0;
    while (n--) {
        x = x << 1 | (r->pos < r->end ? r->p[r->pos >> 3] >> (7 - (r->pos & 7)) & 1 : 0);
        r->pos++;
    }
    return x;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static uint8_t nib_xor(const uint8_t *p, uint32_t n)
{
    uint8_t x = 0;
    for (uint32_t i = 0; i < n; i++) x ^= p[i] ^ p[i] >> 4;
    return x & 15;
}

/* one access unit at the start of buf, len bytes: 0 when it doesn't check out */
static int access_unit(struct thdview *v, const uint8_t *a, uint32_t len)
{
    struct rd r = { a, 32, len * 8 };
    if (be32(a + 4) == THD_SYNC) {
        r.pos += 32 + 32 + 16;
        v->evo_on = bits(&r, 16) >> 12 & 1;
        r.pos += 32;
        v->substreams = (int)bits(&r, 4);
        r.pos += 4 + 8 + 63;
        if (bits(&r, 1)) {
            uint32_t s = r.pos;
            r.pos = s + ((bits(&r, 4) + 1) << 4);
        }
        r.pos += 16;
    }
    if (!v->substreams || (r.pos & 7)) return 0;
    uint32_t dir = r.pos, endp = 0;
    for (int k = 0; k < v->substreams; k++) {
        uint32_t extra = bits(&r, 1);
        r.pos += 3;
        endp = bits(&r, 12);
        if (extra) r.pos += 16;
    }
    if (r.pos & 7 || r.pos > r.end || (nib_xor(a, 4) ^ nib_xor(a + dir / 8, (r.pos - dir) / 8)) != 15) return 0;
    r.pos += endp << 4;
    if (!v->evo_on || r.pos + 16 >= r.end) return 1;
    uint32_t chk = bits(&r, 4), el = bits(&r, 12);
    if (!chk && !el) return 1;
    r.pos += 4;
    uint32_t eb = bits(&r, 12);
    if ((r.pos & 7) || !eb || r.pos / 8 + eb > len) return 1;
    if (oamd_parse_evo(a + r.pos / 8, eb, EVO_SAMPLES, &v->sc) > 0) { v->got = 1; v->md++; }
    return 1;
}

static void units(struct thdview *v)
{
    uint32_t k = 0;
    for (;;) {
        if (!v->synced) {
            uint32_t i = k + 4;
            while (i + 4 <= v->n && be32(v->buf + i) != THD_SYNC) i++;
            if (i + 4 > v->n) { if (v->n > k + 7) k = v->n - 7; break; }
            k = i - 4;
            v->synced = 1;
        }
        while (k + 2 <= v->n && !v->buf[k] && !v->buf[k + 1]) k += 2; /* MAT padding between units */
        if (k + 4 > v->n) break;
        uint32_t len = ((uint32_t)(v->buf[k] & 15) << 8 | v->buf[k + 1]) * 2;
        if (len < 8) { v->synced = 0; v->bad++; k++; continue; }
        if (k + len > v->n) {
            if (len > THDVIEW_BUF / 2) { v->synced = 0; v->bad++; k++; continue; }
            break;
        }
        if (!access_unit(v, v->buf + k, len)) { v->synced = 0; v->bad++; k++; continue; }
        v->aus++;
        if (v->au_fn) v->au_fn(v->au_ctx, v->buf + k, len);
        k += len;
    }
    memmove(v->buf, v->buf + k, v->n - k);
    v->n -= k;
}

/* IEC 61937: the next MAT burst's preamble (LE words Pa Pb Pc Pd); bytes used */
static uint32_t iec_header(struct thdview *v, const uint8_t *d, uint32_t len)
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
        if (v->hn < 4 && c != pre[v->hn]) { v->hn = c == pre[0]; continue; }
        v->hdr[v->hn++] = c;
    }
    if (v->hn == 8) {
        uint32_t pd = (uint32_t)v->hdr[6] | (uint32_t)v->hdr[7] << 8;
        v->hn = 0;
        v->odd = 0;
        v->matpos = 0;
        if ((v->hdr[4] & 0x1f) == IEC_MAT) v->need = pd && pd <= MAT_FRAME ? (pd + 1) & ~1u : MAT_FRAME;
    }
    return (uint32_t)(d - s);
}

/* MAT's start, middle and end codes are not TrueHD */
static int mat_code(uint32_t pos)
{
    return pos < 20 || (pos >= 30708 && pos < 30720) || pos >= MAT_FRAME - 16;
}

int thdview_feed(struct thdview *v, const void *data, uint32_t len, uint64_t now_ms)
{
    const uint8_t *d = data;
    while (len) {
        if (v->iec && !v->need) {
            uint32_t c = iec_header(v, d, len);
            d += c;
            len -= c;
            continue;
        }
        uint32_t room = THDVIEW_BUF - 2 - v->n, take = len < room ? len : room;
        if (!v->iec) {
            memcpy(v->buf + v->n, d, take);
            v->n += take;
        } else {
            if (take > v->need) take = v->need;
            for (uint32_t i = 0; i < take; i++) {
                if (!v->odd) v->carry = d[i];
                else {
                    if (!mat_code(v->matpos)) v->buf[v->n++] = d[i];
                    if (!mat_code(v->matpos + 1)) v->buf[v->n++] = v->carry;
                    v->matpos += 2;
                }
                v->odd ^= 1;
            }
            v->need -= take;
        }
        d += take;
        len -= take;
        units(v);
        if (v->n >= THDVIEW_BUF - 2) { v->n = 0; v->synced = 0; }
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
