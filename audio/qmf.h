#pragma once
/* 64-band complex QMF analysis (ETSI TS 103 420 clause 7.2), reduced to band power. */
#include "joc.h"

#define QMF_LEN 640

/* one per channel: the last 640 input samples */
struct qmf { float x[QMF_LEN + JOC_TS * 64]; };

void qmf_init(void);
/* pcm: JOC_TS * 64 new samples; e[ts][sb] = |Q|^2 */
void qmf_power(struct qmf *q, const float *pcm, float e[JOC_TS][JOC_SB]);
