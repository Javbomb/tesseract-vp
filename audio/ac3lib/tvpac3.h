#pragma once
/* libtvpac3.so: FFmpeg 7.1's E-AC-3 decoder (LGPL, see NOTICE.md) reduced to what the object view needs, the
 * scaled MDCT coefficients of each block. No IMDCT is run and no PCM is produced. One decoder per process. */
#include <stdint.h>

/* called for each coded channel of each block, from inside tvpac3_decode: ch in bitstream order (LFE last), blk 0..5,
 * 256 coefficients (an LFE has 7) */
typedef void (*tvpac3_hook)(int ch, int blk, const float *coef);

void *tvpac3_open(tvpac3_hook hook);
/* one E-AC-3 independent syncframe; 1 when decoded, with the block count and coded channels (LFE included) */
int tvpac3_decode(void *h, const uint8_t *frame, int len, int *blocks, int *channels);
void tvpac3_close(void *h);

/* TrueHD: one access unit at a time (the decoder starts at a major sync). energy[8] gets each 7.1 channel's summed
 * square over the decoded samples, full scale 1.0, in the order L C R LFE Lss Rss Lrs Rrs. Returns the samples
 * decoded (0 for none yet). */
void *tvpac3_thd_open(void);
int tvpac3_thd_decode(void *h, const uint8_t *au, int len, float energy[8]);
void tvpac3_thd_close(void *h);
