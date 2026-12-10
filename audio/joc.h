#pragma once
/* JOC side information (ETSI TS 103 420 clause 6): decode the upmix matrices and turn the downmix's QMF band
 * energies into per-object energies. Measurement prototype, not wired into the HAL. */
#include <stdint.h>

#define JOC_OBJ 16
#define JOC_CH 7
#define JOC_SB 64
#define JOC_TS 24 /* QMF timeslots in a 6-block frame */
#define JOC_BLK 6 /* the frame's audio blocks, 4 timeslots each */
#define JOC_PB 23

struct joc_obj {
    uint8_t present, sparse, quant, slope, ndp, nb, off[2];
    float dq[2][JOC_CH][JOC_PB]; /* dequantised matrix per data point */
};

struct joc_frame {
    unsigned dmx, nch, nobj, syms, bits; /* syms: Huffman codewords read; bits: payload bits used */
    struct joc_obj o[JOC_OBJ];
};

/* Keep one per stream: the matrices each frame ramps from. */
struct joc_state { float prev[JOC_OBJ][JOC_CH][JOC_SB]; };

/* Sparse matrices: pseudocode 2 puts a zero entry at 50 (coarse) or 100 (fine) where dense mode uses 48 or 96;
 * spec_zero 0 uses the latter. Returns the object count, 0 on a malformed payload. */
int joc_parse(const uint8_t *f, uint32_t bitpos, uint32_t bitend, struct joc_frame *jf, int spec_zero);

/* e[ch][ts][sb]: |QMF|^2 of the downmix channels L R C Ls Rs (Lb Rb). out[obj]: summed object energy of the frame. */
void joc_energy(struct joc_state *st, const struct joc_frame *jf, const float e[JOC_CH][JOC_TS][JOC_SB],
                float out[JOC_OBJ]);

/* The same for energies that are constant over each audio block's 4 timeslots (an MDCT band energy is): e[ch][block][sb].
 * The ramps are summed in closed form and no float sum runs along the bands, so it vectorises without fast-math. */
void joc_energy_blk(struct joc_state *st, const struct joc_frame *jf, const float e[JOC_CH][JOC_BLK][JOC_SB],
                    float out[JOC_OBJ]);
