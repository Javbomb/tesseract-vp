/* See tvpac3.h. Part of libtvpac3.so, which also holds FFmpeg 7.1's LGPL code (COPYING.LGPLv2.1). */
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
#include <libavutil/opt.h>

#include "tvpac3.h"

extern void (*ff_ac3_coef_hook)(int ch, int blk, const float *coef);
extern int ff_ac3_skip_imdct;

struct tvpac3 {
    AVCodecContext *cx;
    AVPacket *pk;
    AVFrame *fr;
    uint8_t *buf; /* the frame with the padding the decoder reads past it */
};

#define FRAME_MAX 4096 /* an E-AC-3 syncframe: 2048 words at most */

void *tvpac3_open(tvpac3_hook hook)
{
    const AVCodec *c = avcodec_find_decoder(AV_CODEC_ID_EAC3);
    struct tvpac3 *d = c ? av_mallocz(sizeof(*d)) : NULL;
    if (!d) return NULL;
    d->cx = avcodec_alloc_context3(c);
    d->pk = av_packet_alloc();
    d->fr = av_frame_alloc();
    d->buf = av_mallocz(FRAME_MAX + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!d->cx || !d->pk || !d->fr || !d->buf) goto fail;
    av_log_set_level(AV_LOG_QUIET);
    d->cx->thread_count = 1;
    av_opt_set(d->cx->priv_data, "drc_scale", "0", 0);
    if (avcodec_open2(d->cx, c, NULL) < 0) goto fail;
    ff_ac3_coef_hook = hook;
    ff_ac3_skip_imdct = 1;
    return d;
fail:
    tvpac3_close(d);
    return NULL;
}

int tvpac3_decode(void *h, const uint8_t *frame, int len, int *blocks, int *channels)
{
    struct tvpac3 *d = h;
    if (len < 8 || len > FRAME_MAX) return 0;
    memcpy(d->buf, frame, len);
    memset(d->buf + len, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    d->pk->data = d->buf;
    d->pk->size = len;
    if (avcodec_send_packet(d->cx, d->pk) < 0 || avcodec_receive_frame(d->cx, d->fr) < 0) return 0;
    *blocks = d->fr->nb_samples / 256;
    *channels = d->fr->ch_layout.nb_channels;
    av_frame_unref(d->fr);
    return 1;
}

void tvpac3_close(void *h)
{
    struct tvpac3 *d = h;
    if (!d) return;
    ff_ac3_coef_hook = NULL;
    avcodec_free_context(&d->cx);
    av_packet_free(&d->pk);
    av_frame_free(&d->fr);
    av_free(d->buf);
    av_free(d);
}

#include <libavutil/channel_layout.h>

struct tvpthd {
    AVCodecContext *cx;
    AVPacket *pk;
    AVFrame *fr;
    uint8_t *buf;
};

#define THD_AU_MAX 8192 /* an access unit's length field counts 16-bit words in 12 bits */

void *tvpac3_thd_open(void)
{
    const AVCodec *c = avcodec_find_decoder(AV_CODEC_ID_TRUEHD);
    struct tvpthd *d = c ? av_mallocz(sizeof(*d)) : NULL;
    if (!d) return NULL;
    d->cx = avcodec_alloc_context3(c);
    d->pk = av_packet_alloc();
    d->fr = av_frame_alloc();
    d->buf = av_mallocz(THD_AU_MAX + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!d->cx || !d->pk || !d->fr || !d->buf) goto fail;
    av_log_set_level(AV_LOG_QUIET);
    d->cx->thread_count = 1;
    if (avcodec_open2(d->cx, c, NULL) < 0) goto fail;
    return d;
fail:
    tvpac3_thd_close(d);
    return NULL;
}

/* our bed order L C R LFE Lss Rss Lrs Rrs; -1 for a channel we don't show */
static int bed_slot(enum AVChannel c)
{
    switch (c) {
    case AV_CHAN_FRONT_LEFT: return 0;
    case AV_CHAN_FRONT_CENTER: return 1;
    case AV_CHAN_FRONT_RIGHT: return 2;
    case AV_CHAN_LOW_FREQUENCY: return 3;
    case AV_CHAN_SIDE_LEFT: return 4;
    case AV_CHAN_SIDE_RIGHT: return 5;
    case AV_CHAN_BACK_LEFT: return 6;
    case AV_CHAN_BACK_RIGHT: return 7;
    default: return -1;
    }
}

int tvpac3_thd_decode(void *h, const uint8_t *au, int len, float energy[8])
{
    struct tvpthd *d = h;
    int total = 0;
    if (len < 4 || len > THD_AU_MAX) return 0;
    memcpy(d->buf, au, len);
    memset(d->buf + len, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    d->pk->data = d->buf;
    d->pk->size = len;
    if (avcodec_send_packet(d->cx, d->pk) < 0) return 0;
    while (avcodec_receive_frame(d->cx, d->fr) >= 0) {
        AVFrame *f = d->fr;
        int nch = f->ch_layout.nb_channels, n = f->nb_samples;
        int planar = av_sample_fmt_is_planar(f->format), s32 = av_get_bytes_per_sample(f->format) == 4;
        float sc = s32 ? 1.f / 2147483648.f : 1.f / 32768.f;
        for (int ch = 0; ch < nch && ch < 16; ch++) {
            int slot = bed_slot(av_channel_layout_channel_from_index(&f->ch_layout, ch));
            if (slot < 0) continue;
            double e = 0;
            for (int i = 0; i < n; i++) {
                float v;
                if (planar) v = s32 ? ((const int32_t *)f->extended_data[ch])[i] * sc : ((const int16_t *)f->extended_data[ch])[i] * sc;
                else v = s32 ? ((const int32_t *)f->data[0])[i * nch + ch] * sc : ((const int16_t *)f->data[0])[i * nch + ch] * sc;
                e += (double)v * v;
            }
            energy[slot] += (float)e;
        }
        total += n;
        av_frame_unref(f);
    }
    return total;
}

void tvpac3_thd_close(void *h)
{
    struct tvpthd *d = h;
    if (!d) return;
    avcodec_free_context(&d->cx);
    av_packet_free(&d->pk);
    av_frame_free(&d->fr);
    av_free(d->buf);
    av_free(d);
}
