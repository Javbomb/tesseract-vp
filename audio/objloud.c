#include "objloud.h"

#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "ac3lib/tvpac3.h"
#include "joc.h"
#include "objpub.h"

struct loud {
    void *dso, *dec;
    void *(*open)(tvpac3_hook);
    int (*decode)(void *, const uint8_t *, int, int *, int *);
    void (*close)(void *);
    float e[JOC_CH][JOC_BLK][JOC_SB]; /* band energies of the downmix per block, JOC channel order; Lb Rb stay 0 */
    float band[5][JOC_SB];            /* the same summed over the blocks */
    float lfe;
    struct joc_frame jf;
    struct joc_state st;
    float obj_db[TVP_OBJ_MAX], bed_db[TVP_BED_CH];
};

static struct loud *g_cur; /* the library's hook has no context; one decoder, one thread */

/* E-AC-3 coded order L C R Ls Rs LFE -> JOC order L R C Ls Rs */
static void hook(int ch, int blk, const float *c)
{
    static const uint8_t map[5] = { 0, 2, 1, 3, 4 };
    struct loud *l = g_cur;
    if (blk > 5 || ch > 5) return;
    if (ch == 5) {
        for (int i = 0; i < 7; i++) l->lfe += c[i] * c[i];
        return;
    }
    /* 4 MDCT bins per QMF band, the block's 4 timeslots alike */
    float *e = l->e[map[ch]][blk], *sum = l->band[map[ch]];
    for (int s = 0; s < JOC_SB; s++) {
        float a = (c[4 * s] * c[4 * s] + c[4 * s + 1] * c[4 * s + 1] + c[4 * s + 2] * c[4 * s + 2] + c[4 * s + 3] * c[4 * s + 3]) * 0.25f;
        e[s] = a;
        sum[s] += a;
    }
}

void loud_reset(struct loud *l)
{
    for (unsigned i = 0; i < TVP_OBJ_MAX; i++) l->obj_db[i] = -100.f;
    for (unsigned i = 0; i < TVP_BED_CH; i++) l->bed_db[i] = -100.f;
    memset(&l->st, 0, sizeof(l->st));
}

struct loud *loud_new(const char *lib)
{
    struct loud *l = calloc(1, sizeof(*l));
    if (!l) return NULL;
    l->dso = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
    if (l->dso) {
        l->open = (void *(*)(tvpac3_hook))dlsym(l->dso, "tvpac3_open");
        l->decode = (int (*)(void *, const uint8_t *, int, int *, int *))dlsym(l->dso, "tvpac3_decode");
        l->close = (void (*)(void *))dlsym(l->dso, "tvpac3_close");
    }
    g_cur = l;
    if (!l->open || !l->decode || !l->close || !(l->dec = l->open(hook))) {
        loud_free(l);
        return NULL;
    }
    loud_reset(l);
    return l;
}

void loud_free(struct loud *l)
{
    if (!l) return;
    if (l->dec) l->close(l->dec);
    if (l->dso) dlclose(l->dso);
    if (g_cur == l) g_cur = NULL;
    free(l);
}

/* dB re a full-scale sine, one-pole smoothed (quick up, slower down), onto 0..65535 */
static uint16_t level(float *cur, float e)
{
    float d = e >= 0.f ? 10.f * log10f(e * (1.f / LOUD_FS) + 1e-10f) : -100.f; /* damaged input can give NaN */
    d = fminf(d, 30.f);
    *cur += (d - *cur) * (d > *cur ? 0.7f : 0.25f);
    float u = (*cur - LOUD_DB_LO) / (LOUD_DB_HI - LOUD_DB_LO);
    return (uint16_t)lrintf(fmaxf(0.f, fminf(1.f, u)) * 65535.f);
}

int loud_au(struct loud *l, const uint8_t *au, uint32_t len, unsigned id0, struct loud_levels *out)
{
    uint32_t jp = 0, je = 0, jq = 0, fs0 = 0;
    int have = 0, blocks, ch;
    for (uint32_t q = 0; q + 6 <= len && !have;) {
        if (au[q] != 0x0B || au[q + 1] != 0x77) return 0;
        uint32_t fs = (((uint32_t)(au[q + 2] & 7) << 8 | au[q + 3]) + 1) * 2;
        if (fs > len - q) return 0;
        if (!q) fs0 = fs;
        if (oamd_joc_payload(au + q, fs, &jp, &je)) { have = 1; jq = q; }
        q += fs;
    }
    if (!have) return 0;
    g_cur = l;
    l->lfe = 0;
    memset(l->band, 0, sizeof(l->band));
    if (!l->decode(l->dec, au, (int)fs0, &blocks, &ch) || blocks != 6 || ch != 6) return 0;
    if (!joc_parse(au + jq, jp, je, &l->jf, 1)) return 0;
    float eo[JOC_OBJ] = { 0 };
    joc_energy_blk(&l->st, &l->jf, l->e, eo);
    memset(out, 0, sizeof(*out));
    for (unsigned i = 0; i < TVP_OBJ_MAX; i++) {
        unsigned o = i - id0;
        int mine = i >= id0 && o < l->jf.nobj;
        float e = mine ? eo[o] : 0.f;
        out->obj[i] = level(&l->obj_db[i], e);
    }
    float ec[5] = { 0 }; /* each block counts its band energy for 4 timeslots */
    for (int c = 0; c < 5; c++) {
        for (int s = 0; s < JOC_SB; s++) ec[c] += l->band[c][s];
        ec[c] *= 4.f;
    }
    /* the 5.1 downmix has no rear pair: Ls Rs fill the side channels */
    const float bed[TVP_BED_CH] = { ec[0], ec[2], ec[1], l->lfe, ec[3], ec[4], 0.f, 0.f };
    for (unsigned i = 0; i < TVP_BED_CH; i++) out->bed[i] = level(&l->bed_db[i], bed[i]);
    return 1;
}

/* ---- the ring and the worker ---- */

static struct { _Atomic uint32_t head, tail; uint8_t buf[LOUD_RING]; } g_ring;
static _Atomic(void *) g_owner;
static _Atomic int g_state, g_quit; /* state: 0 not started, 1 running, -1 no decoder */
static _Atomic uint32_t g_done, g_skipped, g_refused;
static const char *g_lib = LOUD_LIB;
static pthread_t g_thread;

static void ring_put(uint32_t pos, const void *src, uint32_t n)
{
    pos &= LOUD_RING - 1;
    uint32_t a = n < LOUD_RING - pos ? n : LOUD_RING - pos;
    memcpy(g_ring.buf + pos, src, a);
    memcpy(g_ring.buf, (const uint8_t *)src + a, n - a);
}

static void ring_get(uint32_t pos, void *dst, uint32_t n)
{
    pos &= LOUD_RING - 1;
    uint32_t a = n < LOUD_RING - pos ? n : LOUD_RING - pos;
    memcpy(dst, g_ring.buf + pos, a);
    memcpy((uint8_t *)dst + a, g_ring.buf, n - a);
}

static uint32_t rec_size(uint32_t len) { return 8 + ((len + 3) & ~3u); }

/* on the write path: copies a few KB and returns */
static void push(void *ctx, const uint8_t *au, uint32_t len, unsigned id0)
{
    if (atomic_load_explicit(&g_owner, memory_order_relaxed) != ctx) return;
    uint32_t h = atomic_load_explicit(&g_ring.head, memory_order_relaxed);
    uint32_t t = atomic_load_explicit(&g_ring.tail, memory_order_acquire), need = rec_size(len);
    if (LOUD_RING - (h - t) < need) {
        atomic_fetch_add_explicit(&g_refused, 1, memory_order_relaxed);
        return;
    }
    uint32_t hdr[2] = { len, id0 };
    ring_put(h, hdr, 8);
    ring_put(h + 8, au, len);
    atomic_store_explicit(&g_ring.head, h + need, memory_order_release);
}

static float g_budget = LOUD_CPU;

static double cpu_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static double wall_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static void nap(long ms)
{
    struct timespec ts = { 0, ms * 1000000L };
    nanosleep(&ts, NULL);
}

static void *worker(void *arg)
{
    (void)arg;
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
    struct loud *l = loud_new(g_lib);
    if (!l) { atomic_store(&g_state, -1); return NULL; }
    static uint8_t au[OBJVIEW_AU];
    void *seen = NULL;
    double debt = 0, lw = wall_us(); /* CPU spent beyond what the budget has earned */
    unsigned idle = 0;                 /* polls since the last unit */    while (!atomic_load_explicit(&g_quit, memory_order_relaxed)) {
        void *o = atomic_load_explicit(&g_owner, memory_order_acquire);
        if (o != seen) { /* another stream: nothing queued before it counts */
            seen = o;
            atomic_store_explicit(&g_ring.tail, atomic_load_explicit(&g_ring.head, memory_order_acquire), memory_order_release);
            loud_reset(l);
        }
        uint32_t t = atomic_load_explicit(&g_ring.tail, memory_order_relaxed);
        uint32_t h = atomic_load_explicit(&g_ring.head, memory_order_acquire);
        if (!o || t == h) { /* units come every 32 ms: sleep most of it, then look often */
            nap(!o ? 200 : !idle++ ? 20 : idle < 9 ? 4 : 40);
            continue;
        }
        idle = 0;
        uint32_t n = 0, p = t, last = t, hdr[2];
        while (p != h && n < 64) { /* behind: all but the newest unit are dropped */
            ring_get(p, hdr, 8);
            last = p;
            p += rec_size(hdr[0]);
            n++;
        }
        if (n > LOUD_BACKLOG) {
            atomic_fetch_add_explicit(&g_skipped, n - 1, memory_order_relaxed);
            t = last;
        }
        ring_get(t, hdr, 8);
        uint32_t len = hdr[0];
        double now = wall_us();
        debt = fmax(0., debt - (now - lw) * g_budget);
        lw = now;
        if (debt > LOUD_DEBT_US) { /* over budget: this unit is not decoded */
            atomic_fetch_add_explicit(&g_skipped, 1, memory_order_relaxed);
        } else if (len <= sizeof(au)) {
            ring_get(t + 8, au, len);
            struct loud_levels lv;
            double c0 = cpu_us();
            if (loud_au(l, au, len, hdr[1], &lv)) {
                objpub_levels(lv.obj, lv.bed);
                atomic_fetch_add_explicit(&g_done, 1, memory_order_relaxed);
            }
            debt += cpu_us() - c0;
        }
        atomic_store_explicit(&g_ring.tail, t + rec_size(len), memory_order_release);
    }
    loud_free(l);
    return NULL;
}

void objloud_set_lib(const char *path) { g_lib = path; }
void objloud_set_budget(float share) { g_budget = share; }

double objloud_cpu_us(void)
{
    clockid_t id;
    struct timespec ts;
    if (atomic_load(&g_state) <= 0 || pthread_getcpuclockid(g_thread, &id) || clock_gettime(id, &ts)) return 0;
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

int objloud_start(void)
{
    int z = 0;
    if (!atomic_compare_exchange_strong(&g_state, &z, 1)) return z > 0 ? 0 : -1;
    atomic_store(&g_quit, 0);
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 256 * 1024);
    int rc = pthread_create(&g_thread, &a, worker, NULL);
    pthread_attr_destroy(&a);
    if (rc) { atomic_store(&g_state, -1); return -1; }
    return 0;
}

void objloud_stop(void)
{
    if (atomic_load(&g_state) == 0) return;
    atomic_store(&g_quit, 1);
    pthread_join(g_thread, NULL);
    atomic_store(&g_state, 0);
    atomic_store(&g_owner, NULL);
    atomic_store(&g_ring.tail, atomic_load(&g_ring.head));
}

int objloud_claim(struct objview *v)
{
    void *none = NULL;
    if (atomic_load(&g_state) < 0 || !atomic_compare_exchange_strong(&g_owner, &none, v)) return 0;
    objview_au_sink(v, push, v);
    return 1;
}

void objloud_release(struct objview *v)
{
    void *me = v;
    if (!v || !atomic_compare_exchange_strong(&g_owner, &me, NULL)) return;
    objview_au_sink(v, NULL, NULL);
}

void objloud_stats(uint32_t *done, uint32_t *skipped, uint32_t *refused)
{
    *done = atomic_load(&g_done);
    *skipped = atomic_load(&g_skipped);
    *refused = atomic_load(&g_refused);
}
