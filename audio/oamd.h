#pragma once
/* DD+ JOC object metadata: the OAMD and JOC payloads (ETSI TS 103 420) in an E-AC-3 frame's EMDF container
 * (ETSI TS 102 366 annex H) -> object positions, size and gain. Parse only: no audio decode, no allocation. */
#include "objshm.h"

#define OAMD_MAX 16 /* TS 103 420 clause 8.3.2.2: at most 16 bed, ISF and dynamic objects */

enum { OAMD_BED = 1, OAMD_ISF, OAMD_DYN };

/* speaker labels of bed objects, TS 103 420 tables 12 and 13 */
enum { RC_L, RC_R, RC_C, RC_LFE, RC_LS, RC_RS, RC_LB, RC_RB, RC_TFL, RC_TFR, RC_TSL, RC_TSR, RC_TBL, RC_TBR,
       RC_LW, RC_RW, RC_LFE2 };

/* one object's state in OAMD room coordinates: x 0 left..1 right, y 0 front..1 back, z -1 floor..1 ceiling */
struct oamd_val { float x, y, z, size, gain; };

/* Keep one per stream: it carries each object's state from frame to frame for the ramps. */
struct oamd_scene {
    unsigned n;                      /* dynamic objects in obj[], in our coordinates (objshm.h) */
    struct tvp_obj obj[TVP_OBJ_MAX];
    unsigned count, beds, isf, joc; /* objects in the programme, of them bed and ISF; JOC's object count */
    uint8_t kind[OAMD_MAX];          /* OAMD_BED, OAMD_ISF or OAMD_DYN, in bitstream order */
    uint8_t label[OAMD_MAX];         /* bed objects: RC_*; ISF objects: their index in the ISF layout */
    struct oamd_val cur[OAMD_MAX];
    int valid;
};

/* frame: one E-AC-3 syncframe (independent or dependent substream), sync word first.
 * Returns the programme's object count when the frame carries OAMD (the scene is updated), else 0 and the
 * scene is left as it was, malformed input included. */
int oamd_parse_eac3(const uint8_t *frame, uint32_t len, struct oamd_scene *sc);
/* evo: a TrueHD evolution frame, the same container as EMDF without its sync and length; frame_samples: the
 * samples its updates' timing counts from. Returns the object count as oamd_parse_eac3 does. */
int oamd_parse_evo(const uint8_t *evo, uint32_t len, unsigned frame_samples, struct oamd_scene *sc);
/* The JOC payload (TS 103 420 clause 6) of a frame as bit positions in it; 1 when the frame carries one. */
int oamd_joc_payload(const uint8_t *frame, uint32_t len, uint32_t *bitpos, uint32_t *bitend);
