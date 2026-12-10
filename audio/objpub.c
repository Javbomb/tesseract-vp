#include "objpub.h"

#include <fcntl.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static struct tvp_obj_shm *g_shm;
/* measured loudness (objloud.c) by OAMD object id, used while the latest set is under OBJPUB_LEVELS_MS old */
static _Atomic uint16_t g_lv_obj[TVP_OBJ_MAX], g_lv_bed[TVP_BED_CH];
static _Atomic uint32_t g_lv_ms; /* its time in ms (never 0); 0 none */

static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

/* take the single writer slot; 0 when someone else holds it */
static int begin(uint32_t *s)
{
    uint32_t v = __atomic_load_n(&g_shm->seq, __ATOMIC_RELAXED);
    if ((v & 1) || !__atomic_compare_exchange_n(&g_shm->seq, &v, v + 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 0;
    *s = v + 2;
    return 1;
}

static void end(uint32_t s) { __atomic_store_n(&g_shm->seq, s, __ATOMIC_RELEASE); }

int objpub_open(const char *path)
{
    if (g_shm) return 0;
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    if (ftruncate(fd, sizeof(*g_shm)) < 0) { close(fd); return -1; }
    void *m = mmap(NULL, sizeof(*g_shm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return -1;
    g_shm = m;
    uint32_t s;
    if (begin(&s)) {
        memset((void *)((char *)g_shm + 8), 0, sizeof(*g_shm) - 8);
        g_shm->magic = TVP_OBJ_MAGIC;
        g_shm->t_ms = mono_ms();
        end(s);
    }
    return 0;
}

void objpub_set_format(int fmt, const char *layout)
{
    uint32_t s;
    if (!g_shm || !begin(&s)) return;
    atomic_store_explicit(&g_lv_ms, 0, memory_order_relaxed);
    g_shm->fmt = (uint32_t)fmt;
    g_shm->n = 0;
    memset(g_shm->bed, 0, sizeof(g_shm->bed));
    memset(g_shm->layout, 0, sizeof(g_shm->layout));
    if (layout) strncpy(g_shm->layout, layout, sizeof(g_shm->layout) - 1);
    g_shm->t_ms = mono_ms();
    end(s);
}

void objpub_levels(const uint16_t obj[TVP_OBJ_MAX], const uint16_t bed[TVP_BED_CH])
{
    for (unsigned i = 0; i < TVP_OBJ_MAX; i++) atomic_store_explicit(&g_lv_obj[i], obj[i], memory_order_relaxed);
    for (unsigned i = 0; i < TVP_BED_CH; i++) atomic_store_explicit(&g_lv_bed[i], bed[i], memory_order_relaxed);
    uint32_t t = (uint32_t)mono_ms();
    atomic_store_explicit(&g_lv_ms, t ? t : 1, memory_order_release);
}

void objpub_frame(const struct tvp_obj *objs, unsigned n, const uint16_t bed[TVP_BED_CH])
{
    uint32_t s;
    if (!g_shm || !begin(&s)) return;
    uint32_t lm = atomic_load_explicit(&g_lv_ms, memory_order_acquire);
    int lv = lm && (uint32_t)mono_ms() - lm < OBJPUB_LEVELS_MS;
    if (n > TVP_OBJ_MAX) n = TVP_OBJ_MAX;
    if (n) memcpy(g_shm->objs, objs, n * sizeof(*objs));
    g_shm->n = n;
    if (bed) memcpy(g_shm->bed, bed, sizeof(g_shm->bed));
    for (unsigned i = 0; lv && i < n; i++)
        g_shm->objs[i].gain = atomic_load_explicit(&g_lv_obj[g_shm->objs[i].id % TVP_OBJ_MAX], memory_order_relaxed);
    for (unsigned i = 0; !bed && i < TVP_BED_CH; i++)
        g_shm->bed[i] = lv ? atomic_load_explicit(&g_lv_bed[i], memory_order_relaxed) : 0;
    g_shm->t_ms = mono_ms();
    end(s);
}

int objpub_fmt_for(const char *codec, int atmos, int dtsx)
{
    if (!codec || !strcmp(codec, "none")) return TVP_FMT_NONE;
    if (!strcmp(codec, "eac3")) return atmos == 1 ? TVP_FMT_DDP : TVP_FMT_PCM;
    if (!strcmp(codec, "mat") || !strcmp(codec, "truehd")) return atmos == 1 ? TVP_FMT_TRUEHD : TVP_FMT_PCM;
    if (!strcmp(codec, "dts") || !strcmp(codec, "dtshd")) return dtsx == 1 ? TVP_FMT_DTSX : TVP_FMT_PCM;
    return TVP_FMT_PCM;
}

const char *objpub_layout_for(int fmt, unsigned ch)
{
    if (fmt == TVP_FMT_DDP || fmt == TVP_FMT_TRUEHD || fmt == TVP_FMT_DTSX) return "7.1.4";
    return ch == 2 ? "2.0" : ch == 6 ? "5.1" : ch == 8 ? "7.1" : "";
}
