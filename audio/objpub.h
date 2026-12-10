#pragma once
#include "objshm.h"

/* Maps the shared file (created if missing) and sets format none; 0 on success, -1 leaves publishing off. */
int objpub_open(const char *path);
/* Never blocks: a call that finds the writer busy, or no mapping, does nothing. */
void objpub_set_format(int fmt, const char *layout);
void objpub_frame(const struct tvp_obj *objs, unsigned n, const uint16_t bed[TVP_BED_CH]);
#define OBJPUB_LEVELS_MS 300 /* measured levels older than this are dropped and the metadata gain shows again */
/* Measured loudness 0..65535 by OAMD object id and bed channel; lock-free, from any thread. objpub_frame puts it into
 * the file in place of the objects' metadata gain, and into the bed when it is called without one. */
void objpub_levels(const uint16_t obj[TVP_OBJ_MAX], const uint16_t bed[TVP_BED_CH]);
/* codec names as the wrapper publishes them ("eac3", "mat", "dtshd", "pcm", "none" ...); atmos, dtsx: 1 yes, 0 no, -1 unknown */
int objpub_fmt_for(const char *codec, int atmos, int dtsx);
/* bed layout for a format and the carrier's channel count; "" when the stream does not say */
const char *objpub_layout_for(int fmt, unsigned ch);
