/* Clause numbers: ETSI TS 103 420 V1.2.1 (OAMD, JOC), ETSI TS 102 366 V1.4.1 annex H (EMDF). */
#include "oamd.h"

#include <math.h>
#include <string.h>

#define MAX_BLK 8
#define PAY_OAMD 11
#define PAY_JOC 14

struct br { const uint8_t *p; uint32_t pos, end; int err; };

/* reads past end set err and return 0, so a parse runs to its end and is then rejected */
static uint32_t get(struct br *b, unsigned n)
{
    if (!n) return 0;
    if (b->err || n > b->end - b->pos) { b->err = 1; return 0; }
    uint32_t i = b->pos >> 3, sh = b->pos & 7, nb = (sh + n + 7) >> 3;
    uint64_t w = 0;
    for (uint32_t k = 0; k < nb; k++) w = w << 8 | b->p[i + k];
    b->pos += n;
    return (uint32_t)(w >> (nb * 8 - sh - n)) & (uint32_t)((1ull << n) - 1);
}

static void skip(struct br *b, uint32_t n)
{
    if (b->err || n > b->end - b->pos) b->err = 1;
    else b->pos += n;
}

/* TS 102 366 H.2.1.2.1, with a cap on the groups the fields here can need */
static uint32_t vbits(struct br *b, unsigned n, unsigned max_groups)
{
    uint32_t v = 0;
    for (unsigned g = 1;; g++) {
        v += get(b, n);
        if (!get(b, 1)) break;
        if (g >= max_groups) { b->err = 1; break; }
        v = (v << n) + (1u << n);
    }
    return v;
}

/* TS 103 420 5.5.1 */
static uint32_t vbits_max(struct br *b, unsigned n, unsigned max_groups)
{
    uint32_t v = get(b, n), groups = 1, more = get(b, 1);
    if (max_groups > groups) {
        if (more) v = (v << n) + (1u << n);
        while (more) {
            v += get(b, n);
            more = get(b, 1);
            if (groups >= max_groups) break;
            if (more) { v = (v << n) + (1u << n); groups++; }
        }
    }
    return v;
}

struct pay { uint32_t pos, end, off; int have; };

/* TS 102 366 H.2: the container whose emdf_sync starts at bit pos; 1 when it parses whole */
static int emdf(const uint8_t *f, uint32_t bits, uint32_t pos, struct pay *oamd, struct pay *joc)
{
    static const uint8_t prot[4] = { 0, 8, 32, 128 };
    struct br b = { f, pos + 16, bits, 0 };
    uint32_t len = get(&b, 16);
    if (b.err || len > (bits - b.pos) / 8) return 0;
    b.end = b.pos + len * 8;
    uint32_t ver = get(&b, 2);
    if (ver == 3) ver += vbits(&b, 2, 4);
    if (ver) return 0;
    if (get(&b, 3) == 7) vbits(&b, 3, 4);
    struct pay o = { 0 }, j = { 0 };
    for (int k = 0;; k++) {
        uint32_t id = get(&b, 5);
        if (b.err || k == 32) return 0;
        if (!id) break;
        if (id == 0x1f) id += vbits(&b, 5, 4);
        uint32_t off = 0, so = get(&b, 1);
        if (so) { off = get(&b, 11); skip(&b, 1); }
        if (get(&b, 1)) vbits(&b, 11, 2);
        if (get(&b, 1)) vbits(&b, 2, 4);
        if (get(&b, 1)) skip(&b, 8);
        if (!get(&b, 1)) {
            uint32_t aligned = 0;
            if (!so && (aligned = get(&b, 1))) skip(&b, 2);
            if (so || aligned) skip(&b, 7);
        }
        uint32_t size = vbits(&b, 8, 3);
        if (b.err || size > (b.end - b.pos) / 8) return 0;
        struct pay *p = id == PAY_OAMD ? &o : id == PAY_JOC ? &j : NULL;
        if (p && !p->have) *p = (struct pay){ b.pos, b.pos + size * 8, off, 1 };
        b.pos += size * 8;
    }
    uint32_t pl = get(&b, 2), sl = get(&b, 2);
    if (b.err || !pl) return 0;
    skip(&b, prot[pl] + prot[sl]);
    if (b.err) return 0;
    if (o.have && !oamd->have) *oamd = o;
    if (j.have && !joc->have) *joc = j;
    return 1;
}

/* one property update target: OAMD room coordinates (oamd.h), size 0..1, linear gain */
struct tgt { float x, y, z, size, gain; };

static float gain_bits(uint32_t g) { return powf(10.f, (g < 15 ? 15.f - g : 14.f - g) / 20.f); }

/* 5.2.1.2: an object past the walls is drawn where its ray from the room centre leaves the room */
static void to_wall(struct tgt *t)
{
    float dx = t->x - 0.5f, dy = t->y - 0.5f, dz = t->z;
    float m = fmaxf(fmaxf(fabsf(dx) * 2, fabsf(dy) * 2), fabsf(dz));
    if (m > 0) { t->x = 0.5f + dx / m; t->y = 0.5f + dy / m; t->z = dz / m; }
}

struct parsed {
    unsigned count, beds, isf, nblk;
    uint8_t kind[OAMD_MAX], label[OAMD_MAX];
    uint32_t start[MAX_BLK], ramp[MAX_BLK];
    struct tgt t[OAMD_MAX][MAX_BLK];
};

static int add_bed(struct parsed *p, int label)
{
    if (p->beds >= OAMD_MAX) return 0;
    p->kind[p->beds] = OAMD_BED;
    p->label[p->beds++] = (uint8_t)label;
    return 1;
}

/* 5.5.3 */
static int program_assignment(struct br *b, struct parsed *p)
{
    static const uint8_t isf_objs[6] = { 4, 8, 10, 14, 15, 30 };
    /* table 12, bit 9 first */
    static const int8_t std[10][2] = { { RC_L, RC_R }, { RC_C, -1 }, { RC_LFE, -1 }, { RC_LS, RC_RS }, { RC_LB, RC_RB },
                                       { RC_TFL, RC_TFR }, { RC_TSL, RC_TSR }, { RC_TBL, RC_TBR }, { RC_LW, RC_RW },
                                       { RC_LFE2, -1 } };
    int ndyn = -1;
    if (get(b, 1)) {
        /* dynamic objects only; an LFE is taken to be the first object, as beds come first (5.6.4.8) */
        if (get(b, 1) && !add_bed(p, RC_LFE)) return 0;
    } else {
        uint32_t cd = get(b, 4);
        if (cd & 8) {
            get(b, 1);
            uint32_t inst = get(b, 1) ? get(b, 3) + 2 : 1;
            for (uint32_t i = 0; i < inst && !b->err; i++) {
                if (get(b, 1)) {
                    if (!add_bed(p, RC_LFE)) return 0;
                } else if (get(b, 1)) {
                    uint32_t m = get(b, 10);
                    for (int k = 0; k < 10; k++)
                        if (m >> (9 - k) & 1)
                            for (int c = 0; c < 2; c++)
                                if (std[k][c] >= 0 && !add_bed(p, std[k][c])) return 0;
                } else {
                    uint32_t m = get(b, 17);
                    for (int k = 0; k < 17; k++)
                        if (m >> (16 - k) & 1 && !add_bed(p, k)) return 0;
                }
            }
        }
        if (cd & 4) {
            uint32_t i = get(b, 3);
            if (i > 5) return 0;
            p->isf = isf_objs[i];
        }
        if (cd & 2) {
            ndyn = (int)get(b, 5);
            if (ndyn == 0x1f) ndyn += (int)get(b, 7);
            ndyn++;
        }
        if (cd & 1) skip(b, (get(b, 4) + 1) * 8);
    }
    if (b->err || p->beds + p->isf > p->count) return 0;
    if (ndyn >= 0 && p->beds + p->isf + (unsigned)ndyn != p->count) return 0;
    for (unsigned i = p->beds; i < p->count; i++) {
        p->kind[i] = i < p->beds + p->isf ? OAMD_ISF : OAMD_DYN;
        p->label[i] = (uint8_t)(i < p->beds + p->isf ? i - p->beds : 0);
    }
    return 1;
}

/* 5.5.5 to 5.5.11 */
static int object_element(struct br *b, struct parsed *p, uint32_t emdf_off)
{
    static const uint8_t so_idx[4] = { 8, 16, 18, 24 };
    static const uint16_t ramp_idx[16] = { 32, 64, 128, 256, 320, 480, 1000, 1001, 1024, 1600, 1601, 1602, 1920, 2000,
                                           2002, 2048 };
    uint32_t soc = get(b, 2), so = soc == 1 ? so_idx[get(b, 2)] : soc == 2 ? get(b, 5) : 0;
    if (soc == 3) return 0;
    p->nblk = get(b, 3) + 1;
    for (unsigned k = 0; k < p->nblk; k++) {
        p->start[k] = emdf_off + so + 32 * get(b, 6);
        uint32_t rc = get(b, 2);
        p->ramp[k] = rc == 0 ? 0 : rc == 1 ? 512 : rc == 2 ? 1536 : get(b, 1) ? ramp_idx[get(b, 4)] : get(b, 11);
    }
    if (!get(b, 1)) skip(b, 5);
    float prev_gain[MAX_BLK] = { 0 };
    for (unsigned j = 0; j < p->count && !b->err; j++) {
        int fixed = p->kind[j] != OAMD_DYN;
        struct tgt v = { 0.5f, 0.5f, 0, 0, 0 };
        int xb = 31, yb = 31, zb = 0;
        for (unsigned k = 0; k < p->nblk; k++) {
            uint32_t off = get(b, 1), bs = off ? 0 : k == 0 ? 1 : get(b, 2);
            if (bs == 0) v.gain = 0;
            if (bs == 1 || bs == 3) {
                uint32_t f = bs == 1 ? 3 : get(b, 2);
                if (f & 2) {
                    uint32_t gi = get(b, 2);
                    v.gain = gi == 0 ? 1.f : gi == 1 ? 0.f : gi == 2 ? gain_bits(get(b, 6)) : j ? prev_gain[k] : 1.f;
                }
                if ((f & 1) && !get(b, 1)) skip(b, 5);
            }
            uint32_t rs = off || fixed ? 0 : k == 0 ? 1 : get(b, 2);
            if (rs == 0) { v.x = v.y = 0.5f; v.z = 0; v.size = 0; xb = yb = 31; zb = 0; }
            if (rs == 1 || rs == 3) {
                uint32_t f = rs == 1 ? 15 : get(b, 4);
                if (f & 8) {
                    if (k && get(b, 1)) {
                        xb += ((int)get(b, 3) ^ 4) - 4;
                        yb += ((int)get(b, 3) ^ 4) - 4;
                        zb += ((int)get(b, 3) ^ 4) - 4;
                        xb = xb < 0 ? 0 : xb > 63 ? 63 : xb;
                        yb = yb < 0 ? 0 : yb > 63 ? 63 : yb;
                        zb = zb < -15 ? -15 : zb > 15 ? 15 : zb;
                    } else {
                        xb = (int)get(b, 6);
                        yb = (int)get(b, 6);
                        int s = (int)get(b, 1);
                        zb = (int)get(b, 4) * (s ? 1 : -1);
                    }
                    v.x = fminf(1.f, xb / 62.f);
                    v.y = fminf(1.f, yb / 62.f);
                    v.z = zb / 15.f;
                    if (get(b, 1)) {
                        if (!get(b, 1)) skip(b, 4);
                        to_wall(&v);
                    }
                }
                if (f & 4) skip(b, 4);
                if (f & 2) {
                    uint32_t si = get(b, 2);
                    if (si == 3) return 0;
                    if (si == 1) v.size = get(b, 5) / 31.f;
                    else if (si == 2) {
                        uint32_t w = get(b, 5), d = get(b, 5), h = get(b, 5), m = w > d ? w : d;
                        v.size = (m > h ? m : h) / 31.f;
                    } else v.size = 0;
                }
                if ((f & 1) && get(b, 1)) skip(b, 5);
                skip(b, 1);
            }
            if (get(b, 1)) skip(b, (get(b, 4) + 1) * 8);
            p->t[j][k] = v;
        }
        for (unsigned k = 0; k < p->nblk; k++) prev_gain[k] = p->t[j][k].gain;
    }
    return !b->err;
}

/* 5.5.2, 5.5.4: the object_element of the payload, other elements skipped by their size */
static int oamd_payload(struct br *b, struct parsed *p, uint32_t emdf_off)
{
    uint32_t ver = get(b, 2);
    if (ver == 3) get(b, 3);
    p->count = get(b, 5);
    if (p->count == 0x1f) p->count += get(b, 7);
    if (++p->count > OAMD_MAX || !program_assignment(b, p)) return 0;
    uint32_t alt = get(b, 1), nel = get(b, 4);
    if (nel == 15) nel += get(b, 5);
    int found = 0;
    for (uint32_t e = 0; e < nel && !b->err; e++) {
        uint32_t id = get(b, 4), size = vbits_max(b, 4, 4) + 1;
        if (b->err || size > (b->end - b->pos) / 8) return 0;
        struct br el = { b->p, b->pos, b->pos + size * 8, 0 };
        uint32_t alt_id = alt ? get(&el, 4) : 0;
        get(&el, 1);
        if (id == 1 && !found && !alt_id) {
            if (!object_element(&el, p, emdf_off)) return 0;
            found = 1;
        }
        b->pos = el.end;
    }
    return found && !b->err;
}

/* the scene at the latest sample this frame's updates reach, each update ramping from where the last one got to */
static void commit(const struct parsed *p, unsigned frame_len, struct oamd_scene *sc)
{
    int reset = !sc->valid || sc->count != p->count || memcmp(sc->kind, p->kind, p->count) ||
                memcmp(sc->label, p->label, p->count);
    uint32_t end = frame_len;
    for (unsigned k = 0; k < p->nblk; k++) if (p->start[k] > end) end = p->start[k];
    sc->n = 0;
    for (unsigned j = 0; j < p->count; j++) {
        struct oamd_val v = sc->cur[j];
        if (reset) v = (struct oamd_val){ p->t[j][0].x, p->t[j][0].y, p->t[j][0].z, p->t[j][0].size, p->t[j][0].gain };
        for (unsigned k = 0; k < p->nblk; k++) {
            uint32_t s = p->start[k], t = k + 1 < p->nblk && p->start[k + 1] < end ? p->start[k + 1] : end;
            float u = t < s ? 0.f : !p->ramp[k] ? 1.f : fminf(1.f, (float)(t - s) / p->ramp[k]);
            const struct tgt *g = &p->t[j][k];
            v.x += (g->x - v.x) * u;
            v.y += (g->y - v.y) * u;
            v.z += (g->z - v.z) * u;
            v.size += (g->size - v.size) * u;
            v.gain += (g->gain - v.gain) * u;
        }
        sc->cur[j] = v;
        if (p->kind[j] != OAMD_DYN || v.gain < 0.001f || sc->n >= TVP_OBJ_MAX) continue;
        float x = 2 * v.x - 1, y = 1 - 2 * v.y;
        sc->obj[sc->n++] = (struct tvp_obj){
            .id = (uint16_t)j,
            .x = (int16_t)lrintf(fmaxf(-1.f, fminf(1.f, x)) * 32767),
            .y = (int16_t)lrintf(fmaxf(-1.f, fminf(1.f, y)) * 32767),
            .z = (uint16_t)lrintf(fmaxf(0.f, fminf(1.f, v.z)) * 65535),
            .size = (uint16_t)lrintf(fmaxf(0.f, fminf(1.f, v.size)) * 65535),
            .gain = (uint16_t)lrintf(fminf(1.f, v.gain) * 65535),
        };
    }
    sc->count = p->count;
    sc->beds = p->beds;
    sc->isf = p->isf;
    memcpy(sc->kind, p->kind, sizeof(sc->kind));
    memcpy(sc->label, p->label, sizeof(sc->label));
    sc->valid = 1;
}

/* the middle byte of the EMDF syncword 0x5838 when the word starts at each of the 8 bit offsets */
static const uint32_t sync_mid[8] = { 0x10004080, 0x01000000, 0, 0x00000001, 0x00000008, 0x00010000, 0x00000002, 0 };

/* the OAMD and JOC payloads of one frame; 1 when OAMD was found */
static int find_payloads(const uint8_t *f, uint32_t len, struct pay *o, struct pay *j)
{
    if (len < 8 || f[0] != 0x0B || f[1] != 0x77) return 0;
    uint32_t bsid = f[5] >> 3, fs = (((uint32_t)(f[2] & 7) << 8 | f[3]) + 1) * 2;
    if (bsid < 11 || bsid > 16 || fs > len) return 0;
    /* the container sits in a skip field or auxdata; where a skip field lies takes decoding every audio block,
     * so look for the syncword and keep what parses as a whole container (H.1, H.2.2.1) */
    uint32_t bits = (fs - 2) * 8;
    for (uint32_t i = 2; i + 2 < fs - 2 && !o->have; i++) {
        uint8_t m = f[i + 1];
        if (!(sync_mid[m >> 5] >> (m & 31) & 1)) continue;
        uint32_t w = (uint32_t)f[i] << 16 | (uint32_t)m << 8 | f[i + 2];
        for (uint32_t s = 0; s < 8; s++)
            if ((w >> (8 - s) & 0xffff) == 0x5838 && emdf(f, bits, i * 8 + s, o, j)) break;
    }
    return o->have;
}

int oamd_joc_payload(const uint8_t *f, uint32_t len, uint32_t *bitpos, uint32_t *bitend)
{
    struct pay o = { 0 }, j = { 0 };
    if (!find_payloads(f, len, &o, &j) || !j.have) return 0;
    *bitpos = j.pos;
    *bitend = j.end;
    return 1;
}

int oamd_parse_eac3(const uint8_t *f, uint32_t len, struct oamd_scene *sc)
{
    static const uint8_t blocks[4] = { 1, 2, 3, 6 };
    struct pay o = { 0 }, j = { 0 };
    if (!find_payloads(f, len, &o, &j)) return 0;
    unsigned nblk = (f[4] >> 6) == 3 ? 6 : blocks[f[4] >> 4 & 3];
    struct parsed p;
    memset(&p, 0, sizeof(p));
    struct br b = { f, o.pos, o.end, 0 };
    if (!oamd_payload(&b, &p, o.off)) return 0;
    if (j.have) {
        struct br jb = { f, j.pos, j.end, 0 };
        uint32_t dmx = get(&jb, 3), n = get(&jb, 6) + 1;
        sc->joc = !jb.err && dmx <= 4 && n <= OAMD_MAX ? n : 0;
    } else sc->joc = 0;
    commit(&p, nblk * 256, sc);
    return (int)p.count;
}

int oamd_parse_evo(const uint8_t *evo, uint32_t len, unsigned frame_samples, struct oamd_scene *sc)
{
    uint8_t f[4 + 4096];
    if (!len || len > sizeof(f) - 4) return 0;
    f[0] = 0x58; f[1] = 0x38; f[2] = (uint8_t)(len >> 8); f[3] = (uint8_t)len;
    memcpy(f + 4, evo, len);
    struct pay o = { 0 }, j = { 0 };
    if (!emdf(f, (len + 4) * 8, 0, &o, &j) || !o.have) return 0;
    struct parsed p;
    memset(&p, 0, sizeof(p));
    struct br b = { f, o.pos, o.end, 0 };
    if (!oamd_payload(&b, &p, o.off)) return 0;
    sc->joc = 0;
    commit(&p, frame_samples, sc);
    return (int)p.count;
}
