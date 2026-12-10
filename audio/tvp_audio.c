/* Wraps the stock Amlogic primary audio HAL; see audio/README.md. */
#define LOG_TAG "TesseractAudio"
#include "hal_types.h"
#include "iec_dtshd.h"
#include "iecpos.h"
#include "objloud.h"
#include "objpub.h"
#include "objview.h"
#include "sniff.h"
#include "thdview.h"
#include "thdloud.h"

#include <android/log.h>
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/system_properties.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

#define TVP_VERSION "1.0"
#define STOCK_HAL "/vendor/lib/hw/audio.primary.amlogic.so"
#define AUD_CAP "/sys/class/amhdmitx/amhdmitx0/aud_cap"

static int g_bypass = 1, g_dsp = 1, g_dtshd = 1, g_loud = 1, g_in_tap = 1, g_iecpos = 1, g_in_hold = 1;

static void *g_stock_dso;
static struct hw_module_t *g_stock_hmi;
static uintptr_t g_stock_base;
static size_t g_stock_size;

static int in_stock(const void *fn)
{
    uintptr_t a = (uintptr_t)fn;
    return g_stock_base && a >= g_stock_base && a < g_stock_base + g_stock_size;
}


struct sink_caps { int bitstream; int dtshd_hbr; int mat; };

static struct sink_caps read_caps(void)
{
    struct sink_caps c = { 0, 0, 0 };
    char buf[2048];
    int fd = open(AUD_CAP, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return c;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return c;
    buf[n] = 0;
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (strchr(line, ',') && strncmp(line, "PCM,", 4) && strncmp(line, "CodingType", 10))
            c.bitstream = 1;
        if (!strncmp(line, "DTS-HD, 8 ch,", 13) && strstr(line, "/192 kHz")) c.dtshd_hbr = 1;
        if (!strncmp(line, "MAT,", 4)) c.mat = 1;
    }
    return c;
}


static int (*stock_set_parameters)(struct audio_hw_device *, const char *);
static atomic_int g_rewrites;
static atomic_int g_hdmi_format = -1;

static void note_hdmi_format(const char *kv)
{
    const char *p = kv ? strstr(kv, "hdmi_format=") : NULL;
    if (p && (p == kv || p[-1] == ';')) atomic_store(&g_hdmi_format, atoi(p + 12));
}

static int tvp_set_parameters(struct audio_hw_device *dev, const char *kv)
{
    const char *hit = NULL;
    if (g_bypass && kv) {
        for (const char *p = strstr(kv, "hdmi_format=5"); p; p = strstr(p + 1, "hdmi_format=5")) {
            char next = p[13];
            if ((p == kv || p[-1] == ';') && (next == 0 || next == ';')) { hit = p; break; }
        }
    }
    if (hit && read_caps().bitstream) {
        size_t len = strlen(kv);
        char *copy = malloc(len + 1);
        if (copy) {
            memcpy(copy, kv, len + 1);
            copy[(hit - kv) + 12] = '6';
            int n = atomic_fetch_add(&g_rewrites, 1);
            if (n < 3 || (n & 255) == 0) LOGI("bypass: '%s' -> '%s' (#%d)", kv, copy, n + 1);
            int rc = stock_set_parameters(dev, copy);
            note_hdmi_format(copy);
            free(copy);
            return rc;
        }
    }
    note_hdmi_format(kv);
    return stock_set_parameters(dev, kv);
}


struct pcm_config_head { unsigned int channels, rate; };
static void *(*real_pcm_open)(unsigned int, unsigned int, unsigned int, struct pcm_config_head *);
static int (*real_pcm_close)(void *);
static int (*real_pcm_write)(void *, const void *, unsigned int);
static int (*real_pcm_read)(void *, void *, unsigned int);
static int (*real_pcm_mmap_read)(void *, void *, unsigned int);
/* HDMI In: the stock HAL reads the receiver's bitstream itself (an audio patch), so the object view taps its reads */
static void in_tap_open(void *pcm, unsigned card, unsigned flags, const struct pcm_config_head *c);
static void in_tap_feed(void *pcm, const void *data, unsigned int count);
static void in_tap_close(void *pcm);
static uint64_t mono_ms(void);
static int (*real_pcm_is_ready)(void *);
static int (*real_asp_command)(int, int, int, void *, void *, void *);

#define PCM_IN 0x10000000u
#define ASP_SET_REFERENCE 141
#define MAX_HDMI_PCM 4

static pthread_mutex_t g_dsp_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { void *pcm; uint32_t rate, ch; int playing; } g_hdmi[MAX_HDMI_PCM];
static void *g_owner;
static int g_changing;
static uint32_t g_park[3] = { 0, 48000, 8 }; /* port 0 = TDM-A dummy bus */
static uint32_t g_applied[3];
static atomic_int g_dsp_events;

static int valid_ref(const uint32_t *v)
{
    static const uint32_t rates[] = { 32000, 44100, 48000, 88200, 96000, 176400, 192000 };
    int ok = 0;
    for (unsigned i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) ok |= v[1] == rates[i];
    return ok && (v[2] == 1 || v[2] == 2 || v[2] == 4 || v[2] == 6 || v[2] == 8);
}

static int hdmi_slot(void *pcm)
{
    for (int i = 0; i < MAX_HDMI_PCM; i++) if (pcm && g_hdmi[i].pcm == pcm) return i;
    return -1;
}

static void set_ref_locked(uint32_t port, uint32_t rate, uint32_t ch, const char *why)
{
    uint32_t v[3] = { port, rate, ch };
    if (!memcmp(v, g_applied, sizeof(v))) return;
    int rc = real_asp_command(0, ASP_SET_REFERENCE, 12, v, NULL, NULL);
    if (rc == 0) memcpy(g_applied, v, sizeof(v)); else g_applied[0] = 9;
    int n = atomic_fetch_add(&g_dsp_events, 1);
    if (n < 40 || (n & 63) == 0)
        LOGI("dsp reference %s: port %u %u Hz %u ch -> %d", why, port, rate, ch, rc);
}

static void park_locked(const char *why)
{
    g_owner = NULL;
    set_ref_locked(g_park[0], g_park[1], g_park[2], why);
}

static int is_hdmi_out(unsigned card, unsigned dev, unsigned flags, const struct pcm_config_head *c)
{
    if (card != 0 || dev != 1 || (flags & PCM_IN) || !c) return 0;
    uint32_t v[3] = { 1, c->rate, c->channels };
    return valid_ref(v);
}

/* vendor.media.audio.tvp.cap = "<skip bytes> <bytes> <rate>" arms one capture of the next HDMI pcm at that rate */
#define CAP_PROP "vendor.media.audio.tvp.cap"
#define CAP_PATH "/data/vendor/audiohal/tvp_cap.bin"
static void *g_cap_pcm;
static int g_cap_fd = -1;
static uint32_t g_cap_skip, g_cap_left;

static void cap_arm(void *pcm, uint32_t rate)
{
    char v[PROP_VALUE_MAX] = "";
    unsigned skip = 0, len = 0, want = 0;
    if (g_cap_fd >= 0 || __system_property_get(CAP_PROP, v) <= 0) return;
    if (sscanf(v, "%u %u %u", &skip, &len, &want) != 3 || !len || want != rate) return;
    g_cap_fd = open(CAP_PATH, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    LOGI("capture: %u bytes after %u at %u Hz -> fd %d (%s)", len, skip, rate, g_cap_fd, g_cap_fd < 0 ? strerror(errno) : "ok");
    __system_property_set(CAP_PROP, "0");
    if (g_cap_fd < 0) return;
    g_cap_pcm = pcm; g_cap_skip = skip; g_cap_left = len;
}

static void cap_write(const uint8_t *d, uint32_t n)
{
    if (g_cap_skip) { uint32_t k = n < g_cap_skip ? n : g_cap_skip; g_cap_skip -= k; d += k; n -= k; }
    if (n > g_cap_left) n = g_cap_left;
    if (n && write(g_cap_fd, d, n) != (ssize_t)n) g_cap_left = 0; else g_cap_left -= n;
    if (!g_cap_left) { close(g_cap_fd); g_cap_fd = -1; g_cap_pcm = NULL; LOGI("capture: done"); }
}

#define WIRE_PROP "vendor.media.audio.tvp.wire"
static pthread_mutex_t g_wire_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_int g_wire_armed;
static struct sniff g_wire;
static void *_Atomic g_wire_pcm;
static void *g_wire_bits_pcm;
static atomic_int g_out_bits;

static void wire_arm(void) { atomic_store(&g_wire_armed, 1); }

static int all_zero(const uint8_t *d, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) if (d[i]) return 0;
    return 1;
}

static void wire_feed(void *pcm, const void *data, uint32_t n)
{
    if (atomic_load(&g_wire_armed) == 1 && all_zero(data, n)) return;
    pthread_mutex_lock(&g_wire_lock);
    int st = atomic_load(&g_wire_armed);
    if (st == 1) { sniff_init(&g_wire, 1, SN_UNKNOWN); atomic_store(&g_wire_armed, 2); }
    if (st && (sniff_feed(&g_wire, data, n) || (g_wire.codec == SN_UNKNOWN && g_wire.fed > (1u << 20)))) {
        const char *c = g_wire.codec == SN_UNKNOWN ? "pcm" : g_wire.codec == SN_TRUEHD && g_wire.atmos < 0 ? "matpcm"
                        : sniff_name(g_wire.codec);
        char v[PROP_VALUE_MAX];
        snprintf(v, sizeof(v), "codec=%s atmos=%d dtsx=%d t=%ld", c, g_wire.atmos, g_wire.dtsx, (long)time(NULL));
        /* a PCM port opened beside a bitstream one (optical and HDMI) must not hide it */
        if (g_wire.codec != SN_UNKNOWN || ((!g_wire_bits_pcm || g_wire_bits_pcm == pcm) && !atomic_load(&g_out_bits))) {
            g_wire_bits_pcm = g_wire.codec != SN_UNKNOWN ? pcm : NULL;
            __system_property_set(WIRE_PROP, v);
            LOGI("hdmi out: %s", v);
        }
        if (atomic_load(&g_wire_armed) == 2) atomic_store(&g_wire_armed, 0);
    }
    pthread_mutex_unlock(&g_wire_lock);
}

/* card0 dev4/5: the SPDIF ports that carry DD+, DD and DTS to HDMI */
static int is_spdif_out(unsigned card, unsigned dev, unsigned flags)
{
    return card == 0 && (dev == 4 || dev == 5) && !(flags & PCM_IN);
}

/* HDMI In from a silent source: the stock HAL's nonblocking read waits ~0.5 s, then passes on one buffer of zeros, so its
   HDMI output opens and closes twice a second and the AV receiver re-locks each time (short black flashes). After 100 ms
   without data the read gets real-time silence instead, so the output stays open; real data takes over on the next read. */
#define PCM_NONBLOCK 0x10u
#define HOLD_AFTER_MS 100
static struct { void *pcm; unsigned bpf, rate; uint64_t last; int quiet; } g_hold;

static void hold_open(void *pcm, unsigned card, unsigned flags, const struct pcm_config_head *c)
{
    static const unsigned char fmt_bytes[] = { 2, 4, 1, 4, 3 }; /* S16_LE, S32_LE, S8, S24_LE, S24_3LE */
    unsigned fmt = ((const unsigned *)c)[4]; /* struct pcm_config: channels, rate, period_size, period_count, format */
    if (!g_in_hold || card != 0 || !(flags & PCM_NONBLOCK) || !c->channels || c->rate < 8000 || fmt > 4) return;
    g_hold.bpf = c->channels * fmt_bytes[fmt];
    g_hold.rate = c->rate;
    g_hold.last = mono_ms();
    g_hold.quiet = 0;
    g_hold.pcm = pcm;
}

static int hold_read(void *pcm, void *data, unsigned int count, int rc)
{
    if (pcm != g_hold.pcm || !count) return rc;
    if (rc > 0) {
        g_hold.last = mono_ms();
        if (g_hold.quiet) { g_hold.quiet = 0; LOGI("HDMI In: sound is back from the source"); }
        return rc;
    }
    if (rc != -EAGAIN || mono_ms() - g_hold.last < HOLD_AFTER_MS) return rc;
    if (!g_hold.quiet) { g_hold.quiet = 1; LOGI("HDMI In: no sound from the source, keeping the output open with silence"); }
    unsigned n = count - count % g_hold.bpf;
    if (!n) return rc;
    usleep((useconds_t)((uint64_t)n / g_hold.bpf * 1000000u / g_hold.rate));
    rc = real_pcm_read(pcm, data, count);
    if (rc != -EAGAIN) return hold_read(pcm, data, count, rc);
    memset(data, 0, n);
    return (int)n;
}

static void *hook_pcm_open(unsigned card, unsigned dev, unsigned flags, struct pcm_config_head *c)
{
    if (flags & PCM_IN) {
        void *p = real_pcm_open(card, dev, flags, c);
        if (p && c) { hold_open(p, card, flags, c); if (g_in_tap) in_tap_open(p, card, flags, c); }
        return p;
    }
    if (is_spdif_out(card, dev, flags)) {
        void *p = real_pcm_open(card, dev, flags, c);
        if (p) { atomic_store(&g_wire_pcm, p); wire_arm(); }
        return p;
    }
    if (!is_hdmi_out(card, dev, flags, c)) return real_pcm_open(card, dev, flags, c);
    uint32_t rate = c->rate, ch = c->channels;
    pthread_mutex_lock(&g_dsp_lock);
    g_changing++;
    park_locked("before-open");
    pthread_mutex_unlock(&g_dsp_lock);

    void *pcm = real_pcm_open(card, dev, flags, c);

    pthread_mutex_lock(&g_dsp_lock);
    g_changing--;
    if (pcm && (!real_pcm_is_ready || real_pcm_is_ready(pcm))) {
        for (int i = 0; i < MAX_HDMI_PCM; i++) if (!g_hdmi[i].pcm) {
            g_hdmi[i].pcm = pcm; g_hdmi[i].rate = rate; g_hdmi[i].ch = ch; g_hdmi[i].playing = 0;
            break;
        }
        cap_arm(pcm, rate);
        atomic_store(&g_wire_pcm, pcm);
        wire_arm();
    }
    pthread_mutex_unlock(&g_dsp_lock);
    return pcm;
}

static int hook_pcm_write(void *pcm, const void *data, unsigned int count)
{
    if (pcm != g_owner || !count) {
        pthread_mutex_lock(&g_dsp_lock);
        int i = hdmi_slot(pcm);
        if (i >= 0 && count && !g_changing) {
            g_hdmi[i].playing = 1;
            g_owner = pcm;
            set_ref_locked(1, g_hdmi[i].rate, g_hdmi[i].ch, "first-write");
        }
        pthread_mutex_unlock(&g_dsp_lock);
    }
    if (pcm == g_cap_pcm && g_cap_fd >= 0) cap_write(data, count);
    if (atomic_load(&g_wire_armed) && pcm == atomic_load(&g_wire_pcm)) wire_feed(pcm, data, count);
    int rc = real_pcm_write(pcm, data, count);
    if (rc != 0 && pcm == g_owner) {
        pthread_mutex_lock(&g_dsp_lock);
        int i = hdmi_slot(pcm);
        if (i >= 0) g_hdmi[i].playing = 0;
        if (g_owner == pcm) park_locked("write-error");
        pthread_mutex_unlock(&g_dsp_lock);
    }
    return rc;
}

static int hook_pcm_read(void *pcm, void *data, unsigned int count)
{
    int rc = hold_read(pcm, data, count, real_pcm_read(pcm, data, count));
    if (rc == 0) in_tap_feed(pcm, data, count);
    return rc;
}

static int hook_pcm_mmap_read(void *pcm, void *data, unsigned int count)
{
    int rc = real_pcm_mmap_read(pcm, data, count);
    if (rc == 0) in_tap_feed(pcm, data, count);
    return rc;
}

static int hook_pcm_close(void *pcm)
{
    if (pcm == g_hold.pcm) g_hold.pcm = NULL;
    in_tap_close(pcm);
    pthread_mutex_lock(&g_wire_lock);
    if (g_wire_bits_pcm == pcm) g_wire_bits_pcm = NULL;
    pthread_mutex_unlock(&g_wire_lock);
    if (pcm == atomic_load(&g_wire_pcm)) {
        void *next = NULL;
        pthread_mutex_lock(&g_dsp_lock);
        for (int k = 0; k < MAX_HDMI_PCM && !next; k++) if (g_hdmi[k].pcm != pcm) next = g_hdmi[k].pcm;
        pthread_mutex_unlock(&g_dsp_lock);
        atomic_store(&g_wire_pcm, next);
        if (next) wire_arm();
    }
    pthread_mutex_lock(&g_dsp_lock);
    int i = hdmi_slot(pcm);
    if (i >= 0) {
        g_changing++;
        if (g_owner == pcm || !g_owner) park_locked("before-close");
        if (pcm == g_cap_pcm && g_cap_fd >= 0) { close(g_cap_fd); g_cap_fd = -1; g_cap_pcm = NULL; }
    }
    pthread_mutex_unlock(&g_dsp_lock);

    int rc = real_pcm_close(pcm);

    if (i >= 0) {
        pthread_mutex_lock(&g_dsp_lock);
        if (g_hdmi[i].pcm == pcm) g_hdmi[i].pcm = NULL;
        g_changing--;
        pthread_mutex_unlock(&g_dsp_lock);
    }
    return rc;
}

static int hook_asp_command(int a0, int cmd, int len, void *data, void *b, void *c)
{
    if (a0 != 0 || cmd != ASP_SET_REFERENCE || len != 12 || !data)
        return real_asp_command(a0, cmd, len, data, b, c);
    uint32_t v[3];
    memcpy(v, data, sizeof(v));
    pthread_mutex_lock(&g_dsp_lock);
    if (v[0] == 0 && valid_ref(v)) memcpy(g_park, v, sizeof(v));
    if (v[0] == 1) {
        int i = hdmi_slot(g_owner);
        if (i >= 0 && g_hdmi[i].playing && !g_changing) {
            v[1] = g_hdmi[i].rate; v[2] = g_hdmi[i].ch;
        } else {
            memcpy(v, g_park, sizeof(v));
        }
    }
    int rc = real_asp_command(a0, cmd, len, v, b, c);
    if (rc == 0) memcpy(g_applied, v, sizeof(v)); else g_applied[0] = 9;
    if (memcmp(v, data, sizeof(v))) {
        int n = atomic_fetch_add(&g_dsp_events, 1);
        if (n < 40 || (n & 63) == 0)
            LOGI("dsp reference stock request %u/%u/%u steered to %u/%u/%u -> %d",
                 ((uint32_t *)data)[0], ((uint32_t *)data)[1], ((uint32_t *)data)[2], v[0], v[1], v[2], rc);
    }
    pthread_mutex_unlock(&g_dsp_lock);
    return rc;
}

struct got_job { const char *lib; const char *sym; void *hook; void **orig; int patched; };

static int patch_object(struct dl_phdr_info *info, size_t sz, void *arg)
{
    struct got_job *job = arg;
    (void)sz;
    if (!info->dlpi_name || !strstr(info->dlpi_name, job->lib)) return 0;
    const ElfW(Dyn) *dyn = NULL;
    uintptr_t relro_lo = 0, relro_hi = 0;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type == PT_DYNAMIC) dyn = (const ElfW(Dyn) *)(info->dlpi_addr + ph->p_vaddr);
        if (ph->p_type == PT_GNU_RELRO) {
            relro_lo = info->dlpi_addr + ph->p_vaddr;
            relro_hi = relro_lo + ph->p_memsz;
        }
    }
    if (!dyn) return 0;
    const ElfW(Sym) *symtab = NULL;
    const char *strtab = NULL;
    const ElfW(Rel) *rel[2] = { NULL, NULL };
    size_t relsz[2] = { 0, 0 };
    for (const ElfW(Dyn) *d = dyn; d->d_tag != DT_NULL; d++) {
        switch (d->d_tag) {
        case DT_SYMTAB: symtab = (const ElfW(Sym) *)(info->dlpi_addr + d->d_un.d_ptr); break;
        case DT_STRTAB: strtab = (const char *)(info->dlpi_addr + d->d_un.d_ptr); break;
        case DT_JMPREL: rel[0] = (const ElfW(Rel) *)(info->dlpi_addr + d->d_un.d_ptr); break;
        case DT_PLTRELSZ: relsz[0] = d->d_un.d_val; break;
        case DT_REL: rel[1] = (const ElfW(Rel) *)(info->dlpi_addr + d->d_un.d_ptr); break;
        case DT_RELSZ: relsz[1] = d->d_un.d_val; break;
        }
    }
    if (!symtab || !strtab) return 0;
    long page = sysconf(_SC_PAGESIZE);
    for (int t = 0; t < 2; t++) {
        if (!rel[t]) continue;
        for (size_t k = 0; k < relsz[t] / sizeof(ElfW(Rel)); k++) {
            const ElfW(Rel) *r = &rel[t][k];
            unsigned type = ELF32_R_TYPE(r->r_info), si = ELF32_R_SYM(r->r_info);
            if ((type != R_ARM_JUMP_SLOT && type != R_ARM_GLOB_DAT) || !si) continue;
            if (strcmp(strtab + symtab[si].st_name, job->sym)) continue;
            void **slot = (void **)(info->dlpi_addr + r->r_offset);
            if (*slot == job->hook) continue;
            if (!*job->orig) *job->orig = *slot;
            else if (*slot != *job->orig) {
                LOGW("got %s in %s points elsewhere; left alone", job->sym, info->dlpi_name);
                continue;
            }
            uintptr_t pg = (uintptr_t)slot & ~(uintptr_t)(page - 1);
            int ro = (uintptr_t)slot >= relro_lo && (uintptr_t)slot < relro_hi;
            if (ro && mprotect((void *)pg, page, PROT_READ | PROT_WRITE)) {
                LOGE("mprotect %s: %s", info->dlpi_name, strerror(errno));
                continue;
            }
            __atomic_store_n(slot, job->hook, __ATOMIC_SEQ_CST);
            if (ro) mprotect((void *)pg, page, PROT_READ);
            job->patched++;
        }
    }
    return 0;
}

static int got_hook(const char *lib, const char *sym, void *hook, void **orig)
{
    struct got_job job = { lib, sym, hook, orig, 0 };
    dl_iterate_phdr(patch_object, &job);
    return job.patched;
}

static pthread_mutex_t g_got_lock = PTHREAD_MUTEX_INITIALIZER;

static void install_dsp_hooks(void)
{
    static int hal_done, voice_done;
    if (!g_dsp || (hal_done && voice_done)) return;
    pthread_mutex_lock(&g_got_lock);
    int n = 0;
    if (!hal_done) {
        const char *hal = "/audio.primary.amlogic.so";
        int k = got_hook(hal, "asp_command", (void *)hook_asp_command, (void **)&real_asp_command);
        k += got_hook(hal, "pcm_open", (void *)hook_pcm_open, (void **)&real_pcm_open);
        k += got_hook(hal, "pcm_close", (void *)hook_pcm_close, (void **)&real_pcm_close);
        k += got_hook(hal, "pcm_write", (void *)hook_pcm_write, (void **)&real_pcm_write);
        if (g_in_tap || g_in_hold) {
            got_hook(hal, "pcm_read", (void *)hook_pcm_read, (void **)&real_pcm_read);
            got_hook(hal, "pcm_mmap_read", (void *)hook_pcm_mmap_read, (void **)&real_pcm_mmap_read);
        }
        hal_done = k > 0;
        n += k;
    }
    /* the voice library's pcm_* resolve to a different tinyalsa; only its reference requests matter */
    if (!voice_done && real_asp_command) {
        int k = got_hook("/audio.voice.default.so", "asp_command", (void *)hook_asp_command,
                         (void **)&real_asp_command);
        voice_done = k > 0;
        n += k;
    }
    if (!real_pcm_is_ready) {
        void *alsa = dlopen("libamltinyalsa.so", RTLD_NOW | RTLD_NOLOAD);
        if (alsa) real_pcm_is_ready = (int (*)(void *))dlsym(alsa, "pcm_is_ready");
    }
    pthread_mutex_unlock(&g_got_lock);
    if (n) LOGI("dsp reference hooks: %d import slots", n);
}


struct stock_out_ops {
    uint32_t (*get_sample_rate)(const struct audio_stream *);
    size_t (*get_buffer_size)(const struct audio_stream *);
    audio_channel_mask_t (*get_channels)(const struct audio_stream *);
    audio_format_t (*get_format)(const struct audio_stream *);
    int (*standby)(struct audio_stream *);
    ssize_t (*write)(struct audio_stream_out *, const void *, size_t);
    int (*get_render_position)(const struct audio_stream_out *, uint32_t *);
    int (*flush)(struct audio_stream_out *);
    int (*get_presentation_position)(const struct audio_stream_out *, uint64_t *, struct timespec *);
};

struct wrapped_out {
    struct audio_stream_out *out;
    struct stock_out_ops ops;
    uint32_t rate;
    audio_channel_mask_t mask;
    uint32_t ratio;
    struct dtshd_packer pk;
    uint8_t burst[DTSHD_BURST_MAX];
    uint64_t in_bytes, out_bursts;
    uint32_t errors;
    pthread_mutex_t lock;
    struct wrapped_out *next;
};

static pthread_mutex_t g_out_lock = PTHREAD_MUTEX_INITIALIZER;
static struct wrapped_out *g_outs;

static struct wrapped_out *find_out(const void *s)
{
    pthread_mutex_lock(&g_out_lock);
    struct wrapped_out *w = g_outs;
    while (w && (const void *)w->out != s) w = w->next;
    pthread_mutex_unlock(&g_out_lock);
    return w;
}

static uint32_t w_get_sample_rate(const struct audio_stream *s)
{
    struct wrapped_out *w = find_out(s);
    return w ? w->rate : 0;
}

static size_t w_get_buffer_size(const struct audio_stream *s)
{
    struct wrapped_out *w = find_out(s);
    return w ? w->ops.get_buffer_size(s) : 0;
}

static audio_channel_mask_t w_get_channels(const struct audio_stream *s)
{
    struct wrapped_out *w = find_out(s);
    return w ? w->mask : 0;
}

static audio_format_t w_get_format(const struct audio_stream *s)
{
    return find_out(s) ? AUDIO_FORMAT_DTS_HD : 0;
}

static int w_standby(struct audio_stream *s)
{
    struct wrapped_out *w = find_out(s);
    if (!w) return -ENODEV;
    pthread_mutex_lock(&w->lock);
    dtshd_reset(&w->pk);
    pthread_mutex_unlock(&w->lock);
    return w->ops.standby(s);
}

static int w_flush(struct audio_stream_out *s)
{
    struct wrapped_out *w = find_out(s);
    if (!w) return -ENODEV;
    pthread_mutex_lock(&w->lock);
    dtshd_reset(&w->pk);
    pthread_mutex_unlock(&w->lock);
    return w->ops.flush ? w->ops.flush(s) : -ENOSYS;
}

static ssize_t w_write(struct audio_stream_out *s, const void *buf, size_t bytes)
{
    struct wrapped_out *w = find_out(s);
    if (!w) return -ENODEV;
    pthread_mutex_lock(&w->lock);
    w->in_bytes += bytes;
    if (dtshd_push(&w->pk, buf, (uint32_t)bytes) < 0) w->errors++;
    for (;;) {
        int n = dtshd_next_burst(&w->pk, w->burst, sizeof(w->burst));
        if (n == 0) break;
        if (n < 0) {
            if (w->errors++ < 8) LOGW("dtshd: skipped an access unit (%d)", n);
            continue;
        }
        size_t off = 0;
        while (off < (size_t)n) {
            ssize_t wr = w->ops.write(s, w->burst + off, n - off);
            if (wr <= 0) { if (w->errors++ < 8) LOGW("dtshd: stock write %zd", wr); break; }
            off += (size_t)wr;
        }
        if (w->out_bursts++ == 0)
            LOGI("dtshd: first burst, period %u (IEC frames at 768 kHz), %d bytes", w->pk.last_period, n);
    }
    pthread_mutex_unlock(&w->lock);
    return (ssize_t)bytes;
}

static int w_get_render_position(const struct audio_stream_out *s, uint32_t *frames)
{
    struct wrapped_out *w = find_out(s);
    if (!w || !w->ops.get_render_position) return -ENOSYS;
    int rc = w->ops.get_render_position(s, frames);
    if (!rc && frames) *frames /= w->ratio;
    return rc;
}

static int w_get_presentation_position(const struct audio_stream_out *s, uint64_t *frames, struct timespec *ts)
{
    struct wrapped_out *w = find_out(s);
    if (!w || !w->ops.get_presentation_position) return -ENOSYS;
    int rc = w->ops.get_presentation_position(s, frames, ts);
    if (!rc && frames) *frames /= w->ratio;
    return rc;
}

static int (*stock_open_output)(struct audio_hw_device *, audio_io_handle_t, audio_devices_t,
                                audio_output_flags_t, struct audio_config *, struct audio_stream_out **,
                                const char *);
static void (*stock_close_output)(struct audio_hw_device *, struct audio_stream_out *);

static int stream_fns_in_stock(struct audio_stream_out *o)
{
    return in_stock(o->common.get_sample_rate) && in_stock(o->common.get_buffer_size) &&
           in_stock(o->common.get_channels) && in_stock(o->common.get_format) &&
           in_stock(o->common.standby) && in_stock(o->write) &&
           (!o->get_presentation_position || in_stock(o->get_presentation_position)) &&
           (!o->get_render_position || in_stock(o->get_render_position)) &&
           (!o->flush || in_stock(o->flush));
}

static int open_output(struct audio_hw_device *dev, audio_io_handle_t handle, audio_devices_t devices,
                       audio_output_flags_t flags, struct audio_config *config,
                       struct audio_stream_out **out, const char *address)
{
    int want = g_dtshd && config && (config->format & AUDIO_FORMAT_MAIN_MASK) == AUDIO_FORMAT_DTS_HD &&
               (flags & AUDIO_OUTPUT_FLAG_DIRECT) &&
               !(flags & (AUDIO_OUTPUT_FLAG_HW_AV_SYNC | AUDIO_OUTPUT_FLAG_COMPRESS_OFFLOAD |
                          AUDIO_OUTPUT_FLAG_MMAP_NOIRQ)) &&
               config->sample_rate && 192000 % config->sample_rate == 0 && config->sample_rate <= 96000;
    if (want && !read_caps().dtshd_hbr) {
        LOGI("dtshd: sink has no DTS-HD 8ch/192k; stock path");
        want = 0;
    }
    if (!want) return stock_open_output(dev, handle, devices, flags, config, out, address);

    struct audio_config inner = *config;
    inner.format = AUDIO_FORMAT_IEC61937;
    inner.sample_rate = 192000;
    inner.channel_mask = AUDIO_CHANNEL_OUT_7POINT1;
    int rc = stock_open_output(dev, handle, devices, flags, &inner, out, address);
    if (rc || !*out || !stream_fns_in_stock(*out)) {
        LOGW("dtshd: IEC open rc %d (%p); stock DTS-HD path", rc, out ? *out : NULL);
        if (!rc && *out) stock_close_output(dev, *out);
        return stock_open_output(dev, handle, devices, flags, config, out, address);
    }
    struct wrapped_out *w = calloc(1, sizeof(*w));
    if (!w) { stock_close_output(dev, *out); return stock_open_output(dev, handle, devices, flags, config, out, address); }
    struct audio_stream_out *o = *out;
    w->out = o;
    w->rate = config->sample_rate;
    w->mask = config->channel_mask ? config->channel_mask : AUDIO_CHANNEL_OUT_7POINT1;
    w->ratio = 192000 / config->sample_rate;
    pthread_mutex_init(&w->lock, NULL);
    w->ops.get_sample_rate = o->common.get_sample_rate;
    w->ops.get_buffer_size = o->common.get_buffer_size;
    w->ops.get_channels = o->common.get_channels;
    w->ops.get_format = o->common.get_format;
    w->ops.standby = o->common.standby;
    w->ops.write = o->write;
    w->ops.get_render_position = o->get_render_position;
    w->ops.flush = o->flush;
    w->ops.get_presentation_position = o->get_presentation_position;
    pthread_mutex_lock(&g_out_lock);
    w->next = g_outs;
    g_outs = w;
    pthread_mutex_unlock(&g_out_lock);
    o->common.get_sample_rate = w_get_sample_rate;
    o->common.get_buffer_size = w_get_buffer_size;
    o->common.get_channels = w_get_channels;
    o->common.get_format = w_get_format;
    o->common.standby = w_standby;
    o->write = w_write;
    if (o->get_render_position) o->get_render_position = w_get_render_position;
    if (o->flush) o->flush = w_flush;
    if (o->get_presentation_position) o->get_presentation_position = w_get_presentation_position;
    LOGI("dtshd: stream %p opened as IEC 61937 192k 7.1 (content %u Hz, mask %#x, flags %#x)",
         (void *)o, w->rate, config->channel_mask, flags);
    return 0;
}

#define OUT_PROP "vendor.media.audio.tvp.out"
#define OBJ_PATH "/data/vendor/audiohal/tvp_obj.bin"

/* one HDMI In capture at a time: card 0 (the receiver's ports; the voice mics are card 1), 2 or 8 channels */
static void *_Atomic g_in_pcm;
static struct objview g_in_ov;
static struct thdview g_in_tv;
static int g_in_fmt;

/* the brain's Object view setting: off ("0") leaves every stream unhooked */
static int objects_on(void)
{
    char v[PROP_VALUE_MAX] = "";
    return __system_property_get("vendor.media.audio.tvp.obj", v) <= 0 || strcmp(v, "0");
}

static void in_tap_open(void *pcm, unsigned card, unsigned flags, const struct pcm_config_head *c)
{
    (void)flags;
    if (card != 0 || !c || (c->channels != 2 && c->channels != 8) || c->rate < 32000 || !objects_on()) return;
    void *none = NULL;
    if (!atomic_compare_exchange_strong(&g_in_pcm, &none, pcm)) return;
    objview_init(&g_in_ov, 1);
    thdview_init(&g_in_tv, 1);
    g_in_fmt = 0;
}

static void in_tap_found(int fmt)
{
    if (g_in_fmt == fmt) return;
    g_in_fmt = fmt;
    if (objpub_open(OBJ_PATH) == 0) objpub_set_format(fmt, "7.1.4");
    if (fmt == TVP_FMT_DDP && g_loud && objloud_start() == 0) objloud_claim(&g_in_ov);
    LOGI("hdmi in: %s atmos objects", fmt == TVP_FMT_DDP ? "dd+" : "truehd");
}

static void in_tap_feed(void *pcm, const void *data, unsigned int count)
{
    if (!count || pcm != atomic_load_explicit(&g_in_pcm, memory_order_relaxed)) return;
    uint64_t now = mono_ms();
    if (objview_feed(&g_in_ov, data, count, now)) {
        if (g_in_ov.sc.n) in_tap_found(TVP_FMT_DDP);
        objpub_frame(g_in_ov.sc.obj, g_in_ov.sc.n, NULL);
    }
    if (thdview_feed(&g_in_tv, data, count, now)) {
        if (g_in_tv.sc.n) in_tap_found(TVP_FMT_TRUEHD);
        objpub_frame(g_in_tv.sc.obj, g_in_tv.sc.n, NULL);
    }
}

static void in_tap_close(void *pcm)
{
    void *was = pcm;
    if (!pcm || !atomic_compare_exchange_strong(&g_in_pcm, &was, NULL)) return;
    objloud_release(&g_in_ov);
    if (g_in_fmt && objpub_open(OBJ_PATH) == 0) { objpub_frame(NULL, 0, NULL); objpub_set_format(TVP_FMT_NONE, ""); }
    g_in_fmt = 0;
}
#define MAX_PEEK 4

static pthread_mutex_t g_pub_lock = PTHREAD_MUTEX_INITIALIZER;
static const void *g_shown;
static struct peek {
    struct audio_stream_out *o;
    ssize_t (*write)(struct audio_stream_out *, const void *, size_t);
    struct sniff *sn;
    const char *codec, *src;
    int bitstream;
    uint32_t rate, ch;
    struct objview *ov; /* DD+ Atmos: stays hooked after the sniff and feeds the object view */
    struct thdview *tv; /* TrueHD Atmos, likewise */
} g_peek[MAX_PEEK];
/* the stream of each slot that feeds the object view; its writes find it here without the lock */
static struct audio_stream_out *_Atomic g_live[MAX_PEEK];

static void publish(const void *stream, const char *codec, int bitstream, uint32_t rate, uint32_t ch,
                    int atmos, int dtsx, const char *src)
{
    char v[PROP_VALUE_MAX];
    snprintf(v, sizeof(v), "codec=%s bitstream=%d rate=%u ch=%u atmos=%d dtsx=%d t=%ld%s%s", codec, bitstream,
             rate, ch, atmos, dtsx, (long)time(NULL), src ? " src=" : "", src ? src : "");
    pthread_mutex_lock(&g_pub_lock);
    g_shown = stream;
    atomic_store(&g_out_bits, bitstream);
    __system_property_set(OUT_PROP, v);
    pthread_mutex_unlock(&g_pub_lock);
    /* the brain's object view: format and bed layout; DD+ object positions follow from peek_write */
    if (objpub_open(OBJ_PATH) == 0) {
        int f = objpub_fmt_for(codec, atmos, dtsx);
        objpub_set_format(f, objpub_layout_for(f, ch));
    }
}

static const char *iec_name(int codec)
{
    switch (codec) {
    case SN_AC3: return "ac3";
    case SN_EAC3: return "eac3";
    case SN_TRUEHD: return "mat";
    case SN_DTS: return "dts";
    case SN_DTSHD: return "dtshd";
    default: return NULL;
    }
}

static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

/* debug: vendor.media.audio.tvp.appcap = <bytes> saves the start of the next live object stream as the app wrote it */
static int g_app_fd = -2;
static size_t g_app_left;

static void app_cap(const void *buf, size_t bytes)
{
    if (g_app_fd == -2) {
        char v[PROP_VALUE_MAX] = "";
        g_app_fd = -1;
        if (__system_property_get("vendor.media.audio.tvp.appcap", v) > 0 && atol(v) > 0) {
            g_app_left = (size_t)atol(v);
            g_app_fd = open("/data/vendor/audiohal/tvp_app.bin", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        }
    }
    if (g_app_fd < 0 || !g_app_left) return;
    size_t n = bytes < g_app_left ? bytes : g_app_left;
    if (write(g_app_fd, buf, n) != (ssize_t)n) g_app_left = 0; else g_app_left -= n;
    if (!g_app_left) { close(g_app_fd); g_app_fd = -1; }
}

static ssize_t peek_write(struct audio_stream_out *o, const void *buf, size_t bytes)
{
    ssize_t (*orig)(struct audio_stream_out *, const void *, size_t) = NULL;
    struct peek done = { 0 };
    struct objview *drop = NULL;
    struct thdview *tdrop = NULL;
    int thd_live = 0;
    for (int i = 0; i < MAX_PEEK; i++)
        if (atomic_load_explicit(&g_live[i], memory_order_acquire) == o) {
            struct peek *p = &g_peek[i];
            app_cap(buf, bytes);
            if (p->ov && objview_feed(p->ov, buf, (uint32_t)bytes, mono_ms())) objpub_frame(p->ov->sc.obj, p->ov->sc.n, NULL);
            if (p->tv && thdview_feed(p->tv, buf, (uint32_t)bytes, mono_ms())) {
                if (g_loud) thdloud_levels(&p->tv->sc);
                objpub_frame(p->tv->sc.obj, p->tv->sc.n, NULL);
            }
            return p->write(o, buf, bytes);
        }
    pthread_mutex_lock(&g_pub_lock);
    for (int i = 0; i < MAX_PEEK; i++) {
        struct peek *p = &g_peek[i];
        if (p->o != o) continue;
        orig = p->write;
        if (sniff_feed(p->sn, buf, (uint32_t)bytes)) {
            done = *p;
            if (p->sn->iec) done.codec = iec_name(p->sn->codec);
            p->sn = NULL;
            int ddp = p->ov && done.sn->codec == SN_EAC3 && done.sn->atmos == 1;
            thd_live = p->tv && done.sn->codec == SN_TRUEHD && done.sn->atmos == 1;
            if (!ddp) { drop = p->ov; p->ov = NULL; }
            if (!thd_live) { tdrop = p->tv; p->tv = NULL; }
            if (ddp || thd_live) {
                if (ddp && g_loud) objloud_claim(p->ov);
                if (thd_live && g_loud && thdloud_start() == 0) thdloud_claim(p->tv);
                atomic_store_explicit(&g_live[i], o, memory_order_release);
            } else {
                o->write = orig;
                p->o = NULL;
            }
        }
        break;
    }
    pthread_mutex_unlock(&g_pub_lock);
    free(drop);
    free(tdrop);
    if (done.sn) {
        if (done.codec)
            publish(o, done.codec, done.bitstream, done.rate, done.ch, done.sn->atmos, done.sn->dtsx, done.src);
        LOGI("stream %p: %s atmos %d dtsx %d", (void *)o, sniff_name(done.sn->codec), done.sn->atmos, done.sn->dtsx);
        if (thd_live) objpub_set_format(TVP_FMT_TRUEHD, "7.1.4");
        wire_arm();
        free(done.sn);
    }
    return orig ? orig(o, buf, bytes) : -ENODEV;
}

static void peek_start(struct audio_stream_out *o, int iec, int sn_codec, const char *codec, int bitstream,
                       uint32_t rate, uint32_t ch, const char *src)
{
    struct sniff *sn = malloc(sizeof(*sn));
    if (!sn) return;
    sniff_init(sn, iec, sn_codec);
    /* could be DD+: the object view's framer, ready before the first write */
    int obj = objects_on();
    struct objview *ov = obj && (sn_codec == SN_EAC3 || (iec && sn_codec == SN_UNKNOWN)) ? malloc(sizeof(*ov)) : NULL;
    if (ov) objview_init(ov, iec);
    struct thdview *tv = obj && (sn_codec == SN_TRUEHD || (iec && sn_codec == SN_UNKNOWN)) ? malloc(sizeof(*tv)) : NULL;
    if (tv) thdview_init(tv, iec);
    if (ov && g_loud) objloud_start();
    pthread_mutex_lock(&g_pub_lock);
    for (int i = 0; i < MAX_PEEK; i++) if (!g_peek[i].o) {
        g_peek[i] = (struct peek){ o, o->write, sn, codec, src, bitstream, rate, ch, ov, tv };
        o->write = peek_write;
        sn = NULL;
        ov = NULL;
        tv = NULL;
        break;
    }
    pthread_mutex_unlock(&g_pub_lock);
    free(sn);
    free(ov);
    free(tv);
}

/* 2-channel IEC 61937 outputs (DD, DD+, DTS core and HRA: the stock HAL decodes them through MS12) take their position
 * from iecpos.c; 8-channel (HBR) ones keep the stock position, which counts every frame written. */
#define MAX_IEC 4
struct iec_fns {
    ssize_t (*write)(struct audio_stream_out *, const void *, size_t);
    int (*render)(const struct audio_stream_out *, uint32_t *);
    int (*pres)(const struct audio_stream_out *, uint64_t *, struct timespec *);
    int (*flush)(struct audio_stream_out *);
    int (*standby)(struct audio_stream *);
    uint32_t (*latency)(const struct audio_stream_out *);
};
static int ms12_fix_ok(void);
static pthread_mutex_t g_iec_lock = PTHREAD_MUTEX_INITIALIZER;
static struct iec_fns g_iec_fns; /* the stock's, the same for every stock stream: for a stream not found */
static struct iec_out {
    struct audio_stream_out *_Atomic o;
    struct iec_fns fns;
    int obs;                     /* vendor.media.audio.tvp.iecpos=obs: worked out, the stock's handed out */
    int lat;                     /* the stock latency has been read (after the first write, once the HAL is set up) */
    pthread_mutex_t lock;
    struct iecpos p;
    uint64_t frames, skipped;
} g_iec[MAX_IEC] = { /* the locks live as long as the service: a late position read may still hold one at close */
    { .lock = PTHREAD_MUTEX_INITIALIZER }, { .lock = PTHREAD_MUTEX_INITIALIZER },
    { .lock = PTHREAD_MUTEX_INITIALIZER }, { .lock = PTHREAD_MUTEX_INITIALIZER },
};

static struct iec_out *iec_find(const void *s)
{
    for (int i = 0; i < MAX_IEC; i++)
        if ((const void *)atomic_load_explicit(&g_iec[i].o, memory_order_acquire) == s) return &g_iec[i];
    return NULL;
}

static uint64_t mono_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static ssize_t iec_write(struct audio_stream_out *o, const void *buf, size_t bytes)
{
    struct iec_out *w = iec_find(o);
    if (!w) return g_iec_fns.write ? g_iec_fns.write(o, buf, bytes) : -ENODEV;
    uint32_t n = (uint32_t)(bytes / 4), nc = buf ? iecpos_scan(&w->p, buf, n) : n;
    pthread_mutex_lock(&w->lock);
    iecpos_start(&w->p, n);    /* the stock write can block and move the stock count itself */
    pthread_mutex_unlock(&w->lock);
    ssize_t rc = w->fns.write(o, buf, bytes);
    uint32_t took = rc > 0 ? (uint32_t)((size_t)rc / 4) : 0;
    if (took < nc) nc = took;
    uint32_t ms = took && !w->lat && w->fns.latency ? w->fns.latency(o) : 0;
    pthread_mutex_lock(&w->lock);
    iecpos_wrote(&w->p, took, nc, mono_ns());
    if (ms) { iecpos_latency(&w->p, ms); w->lat = 1; }
    w->frames += took;
    w->skipped += nc;
    pthread_mutex_unlock(&w->lock);
    return rc;
}

/* the stock call runs outside our lock: a binder read must never wait behind a write blocked in the HAL */
static uint64_t iec_position(struct iec_out *w, const struct audio_stream_out *o, int *rc, uint64_t *raw,
                             struct timespec *raw_ts, uint64_t *ts_ns, uint64_t *base)
{
    *raw = 0;
    raw_ts->tv_sec = raw_ts->tv_nsec = 0;
    *rc = w->fns.pres(o, raw, raw_ts);
    uint64_t raw_ns = (uint64_t)raw_ts->tv_sec * 1000000000ull + (uint64_t)raw_ts->tv_nsec;
    pthread_mutex_lock(&w->lock);
    uint64_t pos = iecpos_eval(&w->p, *rc == 0, *raw, raw_ns, mono_ns(), ts_ns);
    *base = w->p.base;
    pthread_mutex_unlock(&w->lock);
    return pos;
}

static int iec_get_render_position(const struct audio_stream_out *o, uint32_t *frames)
{
    struct iec_out *w = iec_find(o);
    if (!w) return g_iec_fns.render ? g_iec_fns.render(o, frames) : -ENOSYS;
    if (!frames) return -EINVAL;
    int rc;
    uint64_t raw, ts_ns, base;
    struct timespec raw_ts;
    uint64_t pos = iec_position(w, o, &rc, &raw, &raw_ts, &ts_ns, &base);
    if (w->obs) return w->fns.render(o, frames);
    *frames = (uint32_t)pos;   /* AudioFlinger widens it by the difference, so it may wrap */
    return pos ? 0 : 3;        /* the stock's answer before anything has played (Result::INVALID_STATE) */
}

static int iec_get_presentation_position(const struct audio_stream_out *o, uint64_t *frames, struct timespec *ts)
{
    struct iec_out *w = iec_find(o);
    if (!w) return g_iec_fns.pres ? g_iec_fns.pres(o, frames, ts) : -ENOSYS;
    if (!frames || !ts) return -EINVAL;
    int rc;
    uint64_t raw, ts_ns, base;
    struct timespec raw_ts;
    uint64_t pos = iec_position(w, o, &rc, &raw, &raw_ts, &ts_ns, &base);
    if (w->obs) { *frames = raw; *ts = raw_ts; return rc; }
    pos += base;
    *frames = pos;             /* 0 until something has played: never a stock count from before a flush */
    ts->tv_sec = (time_t)(ts_ns / 1000000000ull);
    ts->tv_nsec = (long)(ts_ns % 1000000000ull);
    return pos ? 0 : rc;
}

static void iec_epoch(struct iec_out *w, const struct audio_stream_out *o, int standby)
{
    uint64_t raw = 0;
    struct timespec ts;
    if (w->fns.pres(o, &raw, &ts)) raw = 0;
    pthread_mutex_lock(&w->lock);
    if (standby) iecpos_standby(&w->p, raw);
    else iecpos_flush(&w->p, raw);
    pthread_mutex_unlock(&w->lock);
}

static int iec_flush(struct audio_stream_out *o)
{
    struct iec_out *w = iec_find(o);
    if (!w) return g_iec_fns.flush ? g_iec_fns.flush(o) : -ENOSYS;
    int rc = w->fns.flush(o);
    iec_epoch(w, o, 0);
    return rc;
}

static int iec_standby(struct audio_stream *s)
{
    struct iec_out *w = iec_find(s);
    if (!w) return g_iec_fns.standby ? g_iec_fns.standby(s) : -ENODEV;
    int rc = w->fns.standby(s);
    iec_epoch(w, (const struct audio_stream_out *)s, 1);
    return rc;
}

/* before peek_start, so the sniffer's write wraps ours and hands it back when done. Only on the stock build the
 * position code was read from (like the ms12_out clear). */
static void iec_attach(struct audio_stream_out *o, audio_output_flags_t flags, uint32_t rate, uint32_t ch)
{
    if (!g_iecpos || ch != 2 ||
        (flags & (AUDIO_OUTPUT_FLAG_HW_AV_SYNC | AUDIO_OUTPUT_FLAG_COMPRESS_OFFLOAD | AUDIO_OUTPUT_FLAG_MMAP_NOIRQ)) ||
        !in_stock(o->write) || !in_stock(o->get_render_position) || !in_stock(o->get_presentation_position) ||
        !in_stock(o->common.standby) || (o->flush && !in_stock(o->flush)) || !ms12_fix_ok())
        return;
    char v[PROP_VALUE_MAX] = "";
    __system_property_get("vendor.media.audio.tvp.iecpos", v);
    if (!strcmp(v, "0")) return;
    if (!rate) rate = o->common.get_sample_rate(&o->common);
    struct iec_out *w = NULL;
    pthread_mutex_lock(&g_iec_lock);
    for (int i = 0; i < MAX_IEC && !w; i++)
        if (!atomic_load(&g_iec[i].o)) w = &g_iec[i];
    if (w) {
        w->fns = (struct iec_fns){ o->write, o->get_render_position, o->get_presentation_position, o->flush,
                                   o->common.standby, in_stock(o->get_latency) ? o->get_latency : NULL };
        if (!g_iec_fns.write) g_iec_fns = w->fns;
        w->obs = !strcmp(v, "obs");
        w->lat = 0;
        pthread_mutex_lock(&w->lock);
        iecpos_init(&w->p, rate);
        w->frames = w->skipped = 0;
        pthread_mutex_unlock(&w->lock);
        atomic_store_explicit(&w->o, o, memory_order_release);
        o->write = iec_write;
        o->get_render_position = iec_get_render_position;
        o->get_presentation_position = iec_get_presentation_position;
        if (o->flush) o->flush = iec_flush;
        o->common.standby = iec_standby;
    }
    pthread_mutex_unlock(&g_iec_lock);
    if (w) LOGI("iecpos: stream %p (%u Hz) counts pause bursts and stalls beside the stock position%s", (void *)o, rate,
                w->obs ? " (observe only)" : "");
}

/* after the sniffer has handed the write back, before the stock close */
static void iec_detach(struct audio_stream_out *o)
{
    pthread_mutex_lock(&g_iec_lock);
    struct iec_out *w = iec_find(o);
    uint64_t frames = 0, skipped = 0, bridged = 0, queue = 0;
    uint32_t rate = 1;
    int counts = 0, obs = 0;
    if (w) {
        o->write = w->fns.write;
        o->get_render_position = w->fns.render;
        o->get_presentation_position = w->fns.pres;
        o->flush = w->fns.flush;
        o->common.standby = w->fns.standby;
        pthread_mutex_lock(&w->lock);
        frames = w->frames;
        skipped = w->skipped;
        bridged = w->p.bridged;
        queue = w->p.qn;
        rate = w->p.rate;
        counts = w->p.nc_in_stock;
        obs = w->obs;
        pthread_mutex_unlock(&w->lock);
        atomic_store(&w->o, NULL);
    }
    pthread_mutex_unlock(&g_iec_lock);
    if (w)
        LOGI("iecpos: stream %p closed%s: %llu ms taken, %llu ms outside codec bursts, HAL queue %llu ms, longest stock "
             "stall bridged %llu ms, stock counts pause %d", (void *)o, obs ? " (observe only)" : "",
             (unsigned long long)(frames * 1000 / rate), (unsigned long long)(skipped * 1000 / rate),
             (unsigned long long)(queue * 1000 / rate), (unsigned long long)(bridged * 1000 / rate), counts);
}

static void describe_open(struct audio_stream_out *o, audio_output_flags_t flags, const struct audio_config *c)
{
    if (c && !(flags & AUDIO_OUTPUT_FLAG_DIRECT) && (c->format & AUDIO_FORMAT_MAIN_MASK)) LOGI("open: flags 0x%x format 0x%x not hooked", flags, c->format);
    if (!(flags & AUDIO_OUTPUT_FLAG_DIRECT) || !c) return;
    uint32_t fmt = c->format, main = fmt & AUDIO_FORMAT_MAIN_MASK, ch = (uint32_t)__builtin_popcount(c->channel_mask);
    int bypass = atomic_load(&g_hdmi_format) == 6;
    int joc = fmt == AUDIO_FORMAT_E_AC3_JOC ? 1 : -1;
    if (main == AUDIO_FORMAT_IEC61937) {
        iec_attach(o, flags, c->sample_rate, ch);
        peek_start(o, 1, SN_UNKNOWN, NULL, 1, c->sample_rate, ch, NULL);
    } else if (main == AUDIO_FORMAT_E_AC3) {
        publish(o, "eac3", 1, 192000, 2, joc, 0, "eac3");
        peek_start(o, 0, SN_EAC3, "eac3", 1, 192000, 2, "eac3");
    } else if (main == AUDIO_FORMAT_AC3) {
        publish(o, "ac3", 1, 48000, 2, 0, 0, "ac3");
    } else if (main == AUDIO_FORMAT_DTS) {
        publish(o, "dts", 1, 48000, 2, 0, 0, "dts");
    } else if (main == AUDIO_FORMAT_DTS_HD) {
        const char *k = bypass ? "dtshd" : "dts";
        publish(o, k, 1, bypass ? 192000 : 48000, bypass ? 8 : 2, 0, -1, "dtshd");
        peek_start(o, 0, SN_DTSHD, k, 1, bypass ? 192000 : 48000, bypass ? 8 : 2, "dtshd");
    } else if (main == AUDIO_FORMAT_DOLBY_TRUEHD) {
        const char *k = bypass ? "mat" : "pcm";
        publish(o, k, bypass, bypass ? 192000 : 48000, bypass ? 8 : ch, -1, 0, "truehd");
        peek_start(o, 0, SN_TRUEHD, k, bypass, bypass ? 192000 : 48000, bypass ? 8 : ch, "truehd");
    } else if (main == 0) {
        publish(o, "pcm", 0, c->sample_rate, ch, 0, 0, NULL);
    }
}

static int tvp_open_output(struct audio_hw_device *dev, audio_io_handle_t handle, audio_devices_t devices,
                           audio_output_flags_t flags, struct audio_config *config,
                           struct audio_stream_out **out, const char *address)
{
    install_dsp_hooks();
    struct audio_config asked = config ? *config : (struct audio_config){ 0 };
    int rc = open_output(dev, handle, devices, flags, config, out, address);
    if (!rc && out && *out && config) describe_open(*out, flags, &asked);
    if (!rc) wire_arm();
    return rc;
}

/* PS7718.5826N's stock HAL keeps adev->ms12_out (+0x10c50) after closing that stream; the next HDMI reconnect with
 * nothing playing reads the freed stream and crashes the audio service (issue #76, armyplace). Only for that build. */
#define MS12_OUT_OFF 0x10c50
#define STOCK_5826N_SIZE 532600
static int ms12_fix_ok(void)
{
    static int ok = -1;
    if (ok < 0) {
        struct stat st;
        ok = !stat("/vendor/lib/hw/audio.primary.amlogic.so", &st) && st.st_size == STOCK_5826N_SIZE;
        LOGI("ms12_out clear on close: %s", ok ? "on" : "off (other stock HAL)");
    }
    return ok;
}

static void tvp_close_output(struct audio_hw_device *dev, struct audio_stream_out *o)
{
    pthread_mutex_lock(&g_pub_lock);
    for (int i = 0; i < MAX_PEEK; i++) if (g_peek[i].o == o) {
        atomic_store(&g_live[i], NULL);
        o->write = g_peek[i].write;
        g_peek[i].o = NULL;
        free(g_peek[i].sn);
        objloud_release(g_peek[i].ov);
        free(g_peek[i].ov);
        thdloud_release(g_peek[i].tv);
        free(g_peek[i].tv);
        g_peek[i].tv = NULL;
        g_peek[i].sn = NULL;
        g_peek[i].ov = NULL;
    }
    int shown = g_shown == o;
    pthread_mutex_unlock(&g_pub_lock);
    iec_detach(o);
    if (shown) publish(NULL, "none", 0, 0, 0, -1, -1, NULL);
    pthread_mutex_lock(&g_out_lock);
    struct wrapped_out **pp = &g_outs, *w = NULL;
    while (*pp && (*pp)->out != o) pp = &(*pp)->next;
    if (*pp) { w = *pp; *pp = w->next; }
    pthread_mutex_unlock(&g_out_lock);
    if (w) {
        o->common.get_sample_rate = w->ops.get_sample_rate;
        o->common.get_buffer_size = w->ops.get_buffer_size;
        o->common.get_channels = w->ops.get_channels;
        o->common.get_format = w->ops.get_format;
        o->common.standby = w->ops.standby;
        o->write = w->ops.write;
        o->get_render_position = w->ops.get_render_position;
        o->flush = w->ops.flush;
        o->get_presentation_position = w->ops.get_presentation_position;
        LOGI("dtshd: stream %p closed: %llu bytes in, %llu bursts, %u resyncs, %u errors", (void *)o,
             (unsigned long long)w->in_bytes, (unsigned long long)w->out_bursts, w->pk.resyncs, w->errors);
    }
    stock_close_output(dev, o);
    if (ms12_fix_ok()) {	/* after the close, which may still use it; only the pointer is compared */
        void **ms12 = (void **)((char *)dev + MS12_OUT_OFF);
        if (*ms12 == (void *)o) { *ms12 = NULL; LOGI("ms12_out cleared with stream %p", (void *)o); }
    }
    if (w) { pthread_mutex_destroy(&w->lock); free(w); }
}


static void read_switches(void)
{
    char v[PROP_VALUE_MAX] = "";
    __system_property_get("persist.vendor.tvp.audio", v);
    if (strstr(v, "nobypass")) g_bypass = 0;
    if (strstr(v, "nodsp")) g_dsp = 0;
    if (strstr(v, "nodtshd")) g_dtshd = 0;
    if (strstr(v, "noloud")) g_loud = 0;
    if (strstr(v, "noinobj")) g_in_tap = 0;
    if (strstr(v, "noinhold")) g_in_hold = 0;
    if (strstr(v, "noiecpos")) g_iecpos = 0;
    LOGI("Tesseract VP audio %s: bypass %d, dsp %d, dtshd %d, loud %d, iecpos %d ('%s')", TVP_VERSION, g_bypass, g_dsp,
         g_dtshd, g_loud, g_iecpos, v);
}

static int find_stock(struct dl_phdr_info *info, size_t sz, void *arg)
{
    (void)sz; (void)arg;
    if (!info->dlpi_name || !strstr(info->dlpi_name, "/audio.primary.amlogic.so")) return 0;
    uintptr_t hi = 0;
    for (int i = 0; i < info->dlpi_phnum; i++)
        if (info->dlpi_phdr[i].p_type == PT_LOAD) {
            uintptr_t end = info->dlpi_phdr[i].p_vaddr + info->dlpi_phdr[i].p_memsz;
            if (end > hi) hi = end;
        }
    g_stock_base = info->dlpi_addr;
    g_stock_size = hi;
    return 1;
}

static pthread_mutex_t g_dev_lock = PTHREAD_MUTEX_INITIALIZER;
static struct audio_hw_device *g_dev;
static int g_dev_refs;

/* the device stays open for the life of the audio service: when audioserver restarts, Fire OS can still call initCheck through
 * its old wrapper after the close, and a freed device (its memory reused by the next open) crashed it again with sound dead */
static int tvp_close_dev(struct hw_device_t *d)
{
    pthread_mutex_lock(&g_dev_lock);
    if (g_dev && d == &g_dev->common && g_dev_refs > 0) g_dev_refs--;
    int refs = g_dev_refs;
    pthread_mutex_unlock(&g_dev_lock);
    LOGI("device %p closed: kept open (%d users)", (void *)d, refs);
    return 0;
}

static int tvp_open(const struct hw_module_t *module, const char *id, struct hw_device_t **device)
{
    (void)module;
    if (!g_stock_dso) {
        g_stock_dso = dlopen(STOCK_HAL, RTLD_NOW);
        if (!g_stock_dso) { LOGE("dlopen %s: %s", STOCK_HAL, dlerror()); return -ENOENT; }
        g_stock_hmi = (struct hw_module_t *)dlsym(g_stock_dso, "HMI");
        if (!g_stock_hmi || !g_stock_hmi->methods || !g_stock_hmi->methods->open) {
            LOGE("stock HAL has no HMI");
            return -ENOENT;
        }
        dl_iterate_phdr(find_stock, NULL);
        read_switches();
    }
    /* one device for every open: a second stock open wipes the first device, and Fire OS may still be using it */
    pthread_mutex_lock(&g_dev_lock);
    if (g_dev) {
        g_dev_refs++;
        *device = &g_dev->common;
        pthread_mutex_unlock(&g_dev_lock);
        LOGI("device %p opened again: shared (%d users)", (void *)g_dev, g_dev_refs);
        return 0;
    }
    pthread_mutex_unlock(&g_dev_lock);
    int rc = -ENODEV;
    /* the stock HAL can also hand back a half-made device right after a crash: close it and open again */
    for (int tries = 0; tries < 6; tries++) {
        *device = NULL;
        rc = g_stock_hmi->methods->open(g_stock_hmi, id, device);
        if (rc || !*device) { usleep(500000); continue; }
        struct audio_hw_device *d = (struct audio_hw_device *)*device;
        if (d->init_check && d->open_output_stream && d->set_parameters && d->close_output_stream) break;
        LOGE("stock HAL gave a half-made device (try %d): opening it again", tries + 1);
        if (d->common.close) d->common.close(&d->common);
        *device = NULL;
        rc = -ENODEV;
        usleep(500000);
    }
    if (rc || !*device) return rc ? rc : -ENODEV;
    struct audio_hw_device *dev = (struct audio_hw_device *)*device;
    pthread_mutex_lock(&g_dev_lock);
    g_dev = dev;
    g_dev_refs = 1;
    dev->common.close = tvp_close_dev;
    pthread_mutex_unlock(&g_dev_lock);
    if (!in_stock(dev->set_parameters) || !in_stock(dev->open_output_stream) ||
        !in_stock(dev->close_output_stream)) {
        LOGE("unexpected device layout; running stock HAL untouched");
        return 0;
    }
    stock_set_parameters = dev->set_parameters;
    stock_open_output = dev->open_output_stream;
    stock_close_output = dev->close_output_stream;
    dev->set_parameters = tvp_set_parameters;
    dev->open_output_stream = tvp_open_output;
    dev->close_output_stream = tvp_close_output;
    install_dsp_hooks();
    struct sink_caps c = read_caps();
    LOGI("device %p wrapped (stock base %#lx); sink bitstream %d, dts-hd hbr %d, mat %d", (void *)dev,
         (unsigned long)g_stock_base, c.bitstream, c.dtshd_hbr, c.mat);
    return 0;
}

static struct hw_module_methods_t tvp_methods = { .open = tvp_open };

__attribute__((visibility("default")))
struct hw_module_t HMI = {
    .tag = HARDWARE_MODULE_TAG,
    .module_api_version = 1,
    .hal_api_version = 0x0100,
    .id = "audio",
    .name = "Tesseract VP audio passthrough (wraps Amlogic primary)",
    .author = "Tesseract VP",
    .methods = &tvp_methods,
};
