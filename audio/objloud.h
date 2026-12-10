#pragma once
/* Per-object loudness for the object view, off the audio write path. The write hook hands each DD+ access unit to a
 * lock-free ring (objview.c, objloud_claim); a low-priority worker thread decodes its MDCT coefficients with libtvpac3.so
 * (FFmpeg's E-AC-3 decoder, no IMDCT), turns them into band energies, applies the JOC matrices (ETSI TS 103 420) for the
 * objects' energies, and publishes loudness 0..65535 through objpub_levels. Nothing here runs on, blocks or allocates
 * in a write. Without the library, the worker or fresh levels, the file keeps the metadata gain. */
#include "objview.h"

#define LOUD_LIB "/vendor/lib/hw/libtvpac3.so"
#define LOUD_RING 65536 /* bytes: about ten access units */
#define LOUD_BACKLOG 4  /* access units waiting; more and all but the newest are skipped */
#define LOUD_FS 6.0f    /* the frame energy of a full-scale sine in one channel (coefficient^2 summed over the frame) */
#define LOUD_CPU 0.018f  /* the share of one core the worker may use; units over it are skipped */
#define LOUD_DEBT_US 1500 /* how far over it, in CPU time, before they are */
#define LOUD_DB_LO -60.f /* dB below a full-scale sine that shows as 0 */
#define LOUD_DB_HI -10.f /* and as 1 */

struct loud_levels {
    uint16_t obj[TVP_OBJ_MAX]; /* by OAMD object index */
    uint16_t bed[TVP_BED_CH];
};

struct loud;
/* The decoder side, run by the worker and callable alone. One at a time per process (the library has one hook). */
struct loud *loud_new(const char *lib);
void loud_free(struct loud *l);
void loud_reset(struct loud *l);
/* One access unit, id0 = OAMD index of its first JOC object. 1 when out holds the smoothed levels it ends at. */
int loud_au(struct loud *l, const uint8_t *au, uint32_t len, unsigned id0, struct loud_levels *out);

/* The worker. objloud_start is cheap and safe to repeat; it only creates the thread (which loads lib). */
void objloud_set_lib(const char *path);
void objloud_set_budget(float share);
/* the worker's CPU time so far */
double objloud_cpu_us(void);
int objloud_start(void);
void objloud_stop(void);
/* Take (and give back) the ring for one stream's view; 1 when it is taken. Not from a write. */
int objloud_claim(struct objview *v);
void objloud_release(struct objview *v);
/* access units decoded, skipped as behind, and refused as the ring was full */
void objloud_stats(uint32_t *done, uint32_t *skipped, uint32_t *refused);
