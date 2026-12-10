#include "qmf.h"

#include <math.h>
#include <string.h>

#include "joc_tables.h"

#define N2 128

static float wr[QMF_LEN];     /* the window, last tap first */
static float tc[N2], ts_[N2]; /* e^(i pi j / 128) pre-twiddle */
static float fc[N2 / 2], fs[N2 / 2];
static uint8_t rev[N2];

void qmf_init(void)
{
    for (int m = 0; m < QMF_LEN; m++) wr[m] = joc_qwin[QMF_LEN - 1 - m];
    for (int j = 0; j < N2; j++) {
        tc[j] = cosf((float)M_PI * j / N2);
        ts_[j] = sinf((float)M_PI * j / N2);
        int r = 0;
        for (int b = 0; b < 7; b++) r |= (j >> b & 1) << (6 - b);
        rev[j] = (uint8_t)r;
    }
    for (int k = 0; k < N2 / 2; k++) {
        fc[k] = cosf(2 * (float)M_PI * k / N2);
        fs[k] = -sinf(2 * (float)M_PI * k / N2);
    }
}

/* radix-2, input already in bit-reversed order */
static void fft(float *re, float *im)
{
    for (int len = 2; len <= N2; len <<= 1) {
        int h = len >> 1, st = N2 / len;
        for (int i = 0; i < N2; i += len)
            for (int k = 0; k < h; k++) {
                float c = fc[k * st], s = fs[k * st];
                float *ar = re + i + k, *ai = im + i + k, *br = ar + h, *bi = ai + h;
                float tr = *br * c - *bi * s, ti = *br * s + *bi * c;
                *br = *ar - tr; *bi = *ai - ti;
                *ar += tr; *ai += ti;
            }
    }
}

void qmf_power(struct qmf *q, const float *pcm, float e[JOC_TS][JOC_SB])
{
    memcpy(q->x + QMF_LEN, pcm, sizeof(float) * JOC_TS * 64);
    for (int t = 0; t < JOC_TS; t++) {
        const float *x = q->x + t * 64 + 64; /* the 640 samples ending at this slot's last one */
        float v[N2], re[N2], im[N2];
        for (int r = 0; r < N2; r++) {
            float a = 0;
            for (int k = 0; k < 5; k++) a += x[r + N2 * k] * wr[r + N2 * k];
            v[r] = a;
        }
        /* u[j] = v[127-j]; the swap of re and im turns the inverse transform into the forward one, same power */
        for (int j = 0; j < N2; j++) {
            float u = v[N2 - 1 - j];
            re[rev[j]] = u * ts_[j];
            im[rev[j]] = u * tc[j];
        }
        fft(re, im);
        for (int s = 0; s < JOC_SB; s++) e[t][s] = re[s] * re[s] + im[s] * im[s];
    }
    memmove(q->x, q->x + JOC_TS * 64, sizeof(float) * QMF_LEN);
}
