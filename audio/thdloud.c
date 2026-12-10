#include "thdloud.h"
#include "objloud.h"
#include "objpub.h"

#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#define WINDOW 1536 /* samples per measurement: 32 ms at 48 kHz, as the object view updates */

/* bed speakers on the floor in our room coordinates, L C R LFE Lss Rss Lrs Rrs */
static const float SPK[8][2] = { { -0.62f, 1 }, { 0, 1 }, { 0.62f, 1 }, { 0, 0 }, { -1, 0 }, { 1, 0 }, { -0.55f, -1 }, { 0.55f, -1 } };

void thdloud_bed_from_energy(const float energy[8], int n, float level[8])
{
    for (int c = 0; c < 8; c++) {
        float ms = n > 0 ? energy[c] / n : 0;                /* a full-scale sine has 0.5 */
        float db = ms > 1e-12f ? 10.f * log10f(ms / 0.5f) : -120.f;
        float v = (db - LOUD_DB_LO) / (LOUD_DB_HI - LOUD_DB_LO);
        level[c] = v < 0 ? 0 : v > 1 ? 1 : v;
    }
}

float thdloud_object_level(const float bed[8], float x, float y)
{
    float sum = 0, w = 0, top = 0;
    for (int c = 0; c < 8; c++) {
        if (c == 3) continue;
        float d = hypotf(x - SPK[c][0], y - SPK[c][1]), k = d < 1.2f ? (1 - d / 1.2f) * (1 - d / 1.2f) : 0;
        sum += k * bed[c];
        w += k;
        if (k > 0.5f && bed[c] > top) top = bed[c];
    }
    /* the nearest loud speaker counts most: an object right on a speaker is as loud as that speaker */
    float avg = w > 0 ? sum / w : 0;
    return avg > top ? avg : 0.5f * (avg + top);
}

/* against the loudest speaker of the moment: in a busy mix the active part of the room glows and the rest dims */
static float relative(float lvl, float loudest)
{
    if (loudest <= 0.01f) return 0;
    float r = lvl / loudest;
    return lvl * r * r;
}

static struct {
    uint8_t buf[THDLOUD_RING];
    atomic_uint head, tail; /* byte positions, head written by the producer, tail by the worker */
    atomic_int run, started, resync;
    struct thdview *_Atomic owner;
    pthread_t th;
    _Atomic float bed[8];
    atomic_uint bed_ms;
    atomic_uint done, skipped, refused;
    _Atomic double cpu_us;
} R;

/* ring copies in at most two pieces */
static void ring_in(unsigned pos, const uint8_t *src, unsigned len)
{
    unsigned o = pos % THDLOUD_RING, a = THDLOUD_RING - o < len ? THDLOUD_RING - o : len;
    memcpy(R.buf + o, src, a);
    if (len > a) memcpy(R.buf, src + a, len - a);
}

static void ring_out(unsigned pos, uint8_t *dst, unsigned len)
{
    unsigned o = pos % THDLOUD_RING, a = THDLOUD_RING - o < len ? THDLOUD_RING - o : len;
    memcpy(dst, R.buf + o, a);
    if (len > a) memcpy(dst + a, R.buf, len - a);
}

static uint32_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

/* producer: one unit as [len u16][bytes]; refused when it doesn't fit */
static void put(void *ctx, const uint8_t *au, uint32_t len)
{
    (void)ctx;
    unsigned h = atomic_load_explicit(&R.head, memory_order_relaxed), t = atomic_load_explicit(&R.tail, memory_order_acquire);
    if (len > 8190 || h - t + len + 2 > THDLOUD_RING) { atomic_fetch_add(&R.refused, 1); return; }
    uint8_t hdr[2] = { (uint8_t)(len >> 8), (uint8_t)len };
    ring_in(h, hdr, 2);
    ring_in(h + 2, au, len);
    atomic_store_explicit(&R.head, h + 2 + len, memory_order_release);
}

static void *worker(void *arg)
{
    (void)arg;
    setpriority(PRIO_PROCESS, 0, 10);
    void *lib = dlopen(LOUD_LIB, RTLD_NOW | RTLD_LOCAL);
    void *(*op)(void) = lib ? (void *(*)(void))dlsym(lib, "tvpac3_thd_open") : NULL;
    int (*dec)(void *, const uint8_t *, int, float *) = lib ? (int (*)(void *, const uint8_t *, int, float *))dlsym(lib, "tvpac3_thd_decode") : NULL;
    void (*cl)(void *) = lib ? (void (*)(void *))dlsym(lib, "tvpac3_thd_close") : NULL;
    void *d = op && dec && cl ? op() : NULL;
    static uint8_t au[8192];
    float e[8] = { 0 }, lv[8], sm[8] = { 0 };
    /* rest: units still to skip after a measured window (half the windows are measured); -1 waits for a major sync */
    int n = 0, rest = -1, used = 0;
    uint32_t idle_ms = 0;
    while (atomic_load(&R.run)) {
        unsigned t = atomic_load_explicit(&R.tail, memory_order_relaxed), h = atomic_load_explicit(&R.head, memory_order_acquire);
        /* a new stream claimed the ring: only this thread moves the tail, so it starts reading at a unit's start */
        if (atomic_exchange(&R.resync, 0)) {
            atomic_store_explicit(&R.tail, h, memory_order_release);
            if (used && d) { cl(d); d = op(); used = 0; }
            rest = -1;
            continue;
        }
        if (t == h || !d) {
            if (!idle_ms) idle_ms = now_ms() | 1;
            usleep(8000);
            continue;
        }
        /* a pause, seek or chapter skip leaves a gap: what follows isn't the decoder's next unit, so start it afresh */
        if (idle_ms && now_ms() - idle_ms >= 60) {
            cl(d);
            if (!(d = op())) break;
            rest = -1;
            used = 0;
        }
        idle_ms = 0;
        /* far behind (a stall): jump to the newest half second and start the window over */
        if (h - t > THDLOUD_RING / 2) {
            while (h - t > 8192) {
                unsigned len = (unsigned)R.buf[t % THDLOUD_RING] << 8 | R.buf[(t + 1) % THDLOUD_RING];
                t += 2 + len;
                atomic_fetch_add(&R.skipped, 1);
            }
            memset(e, 0, sizeof(e));
            n = 0;
        }
        unsigned len = (unsigned)R.buf[t % THDLOUD_RING] << 8 | R.buf[(t + 1) % THDLOUD_RING];
        if (len > sizeof(au)) len = sizeof(au);
        ring_out(t + 2, au, len);
        atomic_store_explicit(&R.tail, t + 2 + len, memory_order_release);
        /* the decoder may only start again at a major sync: skip a window's worth of units, then up to the next one */
        int sync = len > 8 && au[4] == 0xF8 && au[5] == 0x72 && au[6] == 0x6F && au[7] == 0xBA;
        /* a unit whose own length (12 bits, 16-bit words) disagrees is damaged: decode nothing until a major sync */
        if (len < 4 || (unsigned)((au[0] & 0x0f) << 8 | au[1]) * 2 != len) {
            atomic_fetch_add(&R.skipped, 1);
            if (rest >= 0) { cl(d); if (!(d = op())) break; used = 0; }
            rest = -1;
            continue;
        }
        if (rest > 0) { if (--rest == 0) rest = -1; atomic_fetch_add(&R.skipped, 1); continue; }
        if (rest < 0) {
            if (!sync) { atomic_fetch_add(&R.skipped, 1); continue; }
            /* after skipped units the decoder starts afresh: carrying its filter state across a gap in the stream ran
             * FFmpeg's TrueHD filter off the start of its buffer and crashed the audio service */
            if (used) { cl(d); if (!(d = op())) break; }
            rest = 0; memset(e, 0, sizeof(e)); n = 0;
        }
        used = 1;
        struct timespec c0, c1;
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c0);
        n += dec(d, au, (int)len, e);
        atomic_fetch_add(&R.done, 1);
        if (n >= WINDOW) {
            thdloud_bed_from_energy(e, n, lv);
            for (int c = 0; c < 8; c++) {
                sm[c] += (lv[c] - sm[c]) * (lv[c] > sm[c] ? 0.6f : 0.25f); /* quick to rise, slower to fall */
                atomic_store_explicit(&R.bed[c], sm[c], memory_order_relaxed);
            }
            atomic_store_explicit(&R.bed_ms, now_ms() | 1, memory_order_release);
            memset(e, 0, sizeof(e));
            n = 0;
            rest = 38; /* about one window (40 samples a unit) */
        }
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c1);
        atomic_store(&R.cpu_us, atomic_load(&R.cpu_us) + (c1.tv_sec - c0.tv_sec) * 1e6 + (c1.tv_nsec - c0.tv_nsec) / 1e3);
    }
    return NULL;
}

int thdloud_start(void)
{
    int no = 0;
    if (!atomic_compare_exchange_strong(&R.started, &no, 1)) return 0;
    atomic_store(&R.run, 1);
    if (pthread_create(&R.th, NULL, worker, NULL)) { atomic_store(&R.run, 0); atomic_store(&R.started, 0); return -1; }
    pthread_detach(R.th);
    return 0;
}

int thdloud_claim(struct thdview *v)
{
    struct thdview *none = NULL;
    if (!v || !atomic_compare_exchange_strong(&R.owner, &none, v)) return 0;
    atomic_store(&R.resync, 1);
    v->au_ctx = NULL;
    v->au_fn = put;
    return 1;
}

void thdloud_release(struct thdview *v)
{
    struct thdview *was = v;
    if (v && atomic_compare_exchange_strong(&R.owner, &was, NULL)) v->au_fn = NULL;
}

void thdloud_levels(const struct oamd_scene *sc)
{
    unsigned t = atomic_load_explicit(&R.bed_ms, memory_order_acquire);
    if (!t || now_ms() - t > OBJPUB_LEVELS_MS) return;
    float bed[8];
    uint16_t ob[TVP_OBJ_MAX] = { 0 }, bd[TVP_BED_CH];
    float loud = 0;
    for (int c = 0; c < 8; c++) {
        bed[c] = atomic_load_explicit(&R.bed[c], memory_order_relaxed);
        bd[c] = (uint16_t)(bed[c] * 65535);
        if (c != 3 && bed[c] > loud) loud = bed[c];
    }
    for (unsigned i = 0; i < sc->n; i++) {
        float g = relative(thdloud_object_level(bed, sc->obj[i].x / 32767.f, sc->obj[i].y / 32767.f), loud);
        ob[sc->obj[i].id % TVP_OBJ_MAX] = (uint16_t)(g * 65535);
    }
    objpub_levels(ob, bd);
}

void thdloud_stats(uint32_t *done, uint32_t *skipped, uint32_t *refused, double *cpu_us)
{
    *done = atomic_load(&R.done);
    *skipped = atomic_load(&R.skipped);
    *refused = atomic_load(&R.refused);
    *cpu_us = atomic_load(&R.cpu_us);
}
