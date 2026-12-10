#include "joc.h"

#include <string.h>

#include "joc_pbmap.h"
#include "joc_tables.h"

struct br { const uint8_t *p; uint32_t pos, end; int err; unsigned syms; };

static uint32_t bits(struct br *b, unsigned n)
{
    uint32_t v = 0;
    if (b->err || n > b->end - b->pos) { b->err = 1; return 0; }
    for (; n; n--, b->pos++) v = v << 1 | (b->p[b->pos >> 3] >> (7 - (b->pos & 7)) & 1);
    return v;
}

/* pseudocode 4: the tree is walked a bit at a time */
static int huff(struct br *b, const int16_t (*t)[2])
{
    int n = 0;
    b->syms++;
    do n = t[n][bits(b, 1)]; while (n > 0 && !b->err);
    return -n - 1;
}

int joc_parse(const uint8_t *f, uint32_t bitpos, uint32_t bitend, struct joc_frame *jf, int spec_zero)
{
    struct br b = { f, bitpos, bitend, 0, 0 };
    static const uint8_t nch[5] = { 5, 7, 7, 5, 7 };
    memset(jf, 0, sizeof(*jf));
    jf->dmx = bits(&b, 3);
    jf->nobj = bits(&b, 6) + 1;
    unsigned ext = bits(&b, 3);
    if (b.err || jf->dmx > 4 || jf->nobj > JOC_OBJ || ext) return 0;
    unsigned nc = jf->nch = nch[jf->dmx];
    bits(&b, 8 + 10); /* clip gain, sequence counter */
    for (unsigned i = 0; i < jf->nobj; i++) {
        struct joc_obj *o = &jf->o[i];
        if (!(o->present = bits(&b, 1))) continue;
        o->nb = bits(&b, 3);
        o->sparse = bits(&b, 1);
        o->quant = bits(&b, 1);
        o->slope = bits(&b, 1);
        o->ndp = bits(&b, 1) + 1;
        if (o->slope)
            for (unsigned d = 0; d < o->ndp; d++) o->off[d] = bits(&b, 5) + 1;
    }
    for (unsigned i = 0; i < jf->nobj && !b.err; i++) {
        struct joc_obj *o = &jf->o[i];
        if (!o->present) continue;
        unsigned nb = joc_nbands[o->nb], nq = o->quant ? 192 : 96, zero = o->quant ? 96 : 48;
        float k = 820.f / (4096 * (1 + o->quant));
        for (unsigned d = 0; d < o->ndp && !b.err; d++) {
            if (o->sparse) {
                unsigned off = spec_zero ? (o->quant ? 100 : 50) : zero;
                uint8_t idx[JOC_PB], sel[JOC_PB];
                int q[JOC_CH][JOC_PB];
                idx[0] = bits(&b, 3);
                for (unsigned p = 1; p < nb; p++) idx[p] = huff(&b, nc == 5 ? joc_huff_code_5ch_pos_index_sparse
                                                                              : joc_huff_code_7ch_pos_index_sparse);
                const int16_t (*vt)[2] = o->quant ? joc_huff_code_fine_coeff_sparse : joc_huff_code_coarse_coeff_sparse;
                for (unsigned p = 0; p < nb; p++) {
                    int vec = huff(&b, vt);
                    sel[p] = p ? (idx[p - 1] + idx[p]) % nc : idx[0];
                    for (unsigned c = 0; c < nc; c++)
                        q[c][p] = c != sel[p] ? (int)off : p ? (q[c][p - 1] + vec) % (int)nq : ((int)off + vec) % (int)nq;
                }
                for (unsigned c = 0; c < nc; c++)
                    for (unsigned p = 0; p < nb; p++) o->dq[d][c][p] = (q[c][p] - (int)nq / 2) * k;
            } else {
                const int16_t (*mt)[2] = o->quant ? joc_huff_code_fine_generic : joc_huff_code_coarse_generic;
                for (unsigned c = 0; c < nc; c++) {
                    int q = 0;
                    for (unsigned p = 0; p < nb; p++) {
                        int m = huff(&b, mt);
                        q = p ? (q + m) % (int)nq : ((int)zero + m) % (int)nq;
                        o->dq[d][c][p] = (q - (int)nq / 2) * k;
                    }
                }
            }
        }
    }
    jf->syms = b.syms;
    jf->bits = b.pos - bitpos;
    return b.err ? 0 : (int)jf->nobj;
}

void joc_energy(struct joc_state *st, const struct joc_frame *jf, const float e[JOC_CH][JOC_TS][JOC_SB],
                float out[JOC_OBJ])
{
    for (unsigned i = 0; i < jf->nobj; i++) {
        const struct joc_obj *o = &jf->o[i];
        const uint8_t *map = joc_pbmap[o->nb];
        float sum = 0;
        for (unsigned c = 0; c < jf->nch; c++) {
            float *pv = st->prev[i][c], t0[JOC_SB], t1[JOC_SB];
            if (!o->present) { for (unsigned s = 0; s < JOC_SB; s++) t0[s] = t1[s] = pv[s]; }
            else for (unsigned s = 0; s < JOC_SB; s++) {
                t0[s] = o->dq[0][c][map[s]];
                t1[s] = o->dq[o->ndp - 1][c][map[s]];
            }
            for (unsigned ts = 0; ts < JOC_TS; ts++) {
                float m[JOC_SB], acc = 0;
                if (!o->slope) { /* smooth: linear ramps, pseudocode 6 */
                    if (o->ndp == 1 || !o->present) {
                        float u = (ts + 1) / (float)JOC_TS;
                        for (unsigned s = 0; s < JOC_SB; s++) m[s] = pv[s] + (t0[s] - pv[s]) * u;
                    } else if (ts < JOC_TS / 2) {
                        float u = (ts + 1) / (float)(JOC_TS / 2);
                        for (unsigned s = 0; s < JOC_SB; s++) m[s] = pv[s] + (o->dq[0][c][map[s]] - pv[s]) * u;
                    } else {
                        float u = (ts - JOC_TS / 2 + 1) / (float)(JOC_TS - JOC_TS / 2);
                        for (unsigned s = 0; s < JOC_SB; s++) {
                            float a = o->dq[0][c][map[s]];
                            m[s] = a + (o->dq[1][c][map[s]] - a) * u;
                        }
                    }
                } else { /* steep: steps at the data points' timeslots */
                    if (ts < o->off[0]) for (unsigned s = 0; s < JOC_SB; s++) m[s] = pv[s];
                    else if (o->ndp == 1 || ts < o->off[1]) for (unsigned s = 0; s < JOC_SB; s++) m[s] = o->dq[0][c][map[s]];
                    else for (unsigned s = 0; s < JOC_SB; s++) m[s] = o->dq[1][c][map[s]];
                }
                const float *ee = e[c][ts];
                for (unsigned s = 0; s < JOC_SB; s++) acc += m[s] * m[s] * ee[s];
                sum += acc;
            }
            memcpy(pv, t1, sizeof(t1));
        }
        out[i] = sum;
    }
}

/* energy of 4 timeslots m(k) = m0 + B k, k = 0..3, weighted by e */
static void ramp(float acc[JOC_SB], const float *a, const float *t, unsigned len, unsigned nblk, unsigned b0,
                 const float e[JOC_BLK][JOC_SB])
{
    float bv[JOC_SB];
    for (unsigned s = 0; s < JOC_SB; s++) bv[s] = (t[s] - a[s]) * (1.f / len);
    for (unsigned b = 0; b < nblk; b++) {
        const float *ee = e[b0 + b], u = 4.f * b + 1.f;
        for (unsigned s = 0; s < JOC_SB; s++) {
            float m0 = a[s] + bv[s] * u;
            acc[s] += (4.f * m0 * m0 + 12.f * m0 * bv[s] + 14.f * bv[s] * bv[s]) * ee[s];
        }
    }
}

void joc_energy_blk(struct joc_state *st, const struct joc_frame *jf, const float e[JOC_CH][JOC_BLK][JOC_SB],
                    float out[JOC_OBJ])
{
    for (unsigned i = 0; i < jf->nobj; i++) {
        const struct joc_obj *o = &jf->o[i];
        const uint8_t *map = joc_pbmap[o->nb];
        float acc[JOC_SB] = { 0 };
        for (unsigned c = 0; c < jf->nch; c++) {
            float *pv = st->prev[i][c], d0[JOC_SB], d1[JOC_SB];
            if (!o->present) {
                ramp(acc, pv, pv, JOC_TS, JOC_BLK, 0, e[c]);
                continue;
            }
            for (unsigned s = 0; s < JOC_SB; s++) d0[s] = o->dq[0][c][map[s]];
            if (o->ndp > 1)
                for (unsigned s = 0; s < JOC_SB; s++) d1[s] = o->dq[1][c][map[s]];
            if (!o->slope) { /* smooth: linear ramps */
                if (o->ndp == 1) ramp(acc, pv, d0, JOC_TS, JOC_BLK, 0, e[c]);
                else {
                    ramp(acc, pv, d0, JOC_TS / 2, JOC_BLK / 2, 0, e[c]);
                    ramp(acc, d0, d1, JOC_TS / 2, JOC_BLK / 2, JOC_BLK / 2, e[c]);
                }
            } else { /* steep: steps at the data points' timeslots */
                for (unsigned ts = 0; ts < JOC_TS; ts++) {
                    const float *m = ts < o->off[0] ? pv : o->ndp == 1 || ts < o->off[1] ? d0 : d1, *ee = e[c][ts / 4];
                    for (unsigned s = 0; s < JOC_SB; s++) acc[s] += m[s] * m[s] * ee[s];
                }
            }
            memcpy(pv, o->ndp > 1 ? d1 : d0, sizeof(d0));
        }
        float sum = 0;
        for (unsigned s = 0; s < JOC_SB; s++) sum += acc[s];
        out[i] = sum;
    }
}
