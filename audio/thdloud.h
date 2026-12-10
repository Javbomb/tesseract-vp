#pragma once
/* TrueHD loudness for the object view, off the audio write path. TrueHD carries no per-object loudness, so the worker
 * decodes the 7.1 presentation (libtvpac3.so's TrueHD decoder) and measures each channel; each object then shows the
 * level of the speakers around its position. thdview hands access units to a lock-free ring; a nice-10 thread
 * decodes them. Nothing here blocks or allocates in a write. */
#include "thdview.h"

#define THDLOUD_RING 131072 /* bytes of access units waiting */

int thdloud_start(void);
/* Take (and give back) the ring for one stream's view. Not from a write. */
int thdloud_claim(struct thdview *v);
void thdloud_release(struct thdview *v);
/* Just before a frame is published: the objects' and bed levels from the latest measurement (objpub_levels). */
void thdloud_levels(const struct oamd_scene *sc);
/* decoded units, skipped as behind, refused as the ring was full, and the worker's CPU time */
void thdloud_stats(uint32_t *done, uint32_t *skipped, uint32_t *refused, double *cpu_us);

/* The measurement alone (tests): bed levels 0..1 in L C R LFE Lss Rss Lrs Rrs from summed squares over n samples */
void thdloud_bed_from_energy(const float energy[8], int n, float level[8]);
/* an object's level from the bed levels and its position (x -1 left..1 right, y -1 back..1 front) */
float thdloud_object_level(const float bed[8], float x, float y);
