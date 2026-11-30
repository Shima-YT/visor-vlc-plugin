// SPDX-License-Identifier: GPL-3.0-only
// C ABI over the C++ core, so the VLC module itself can stay plain C.
//
// One session owns: the TCP socket, the Annex B splitter, the access-unit
// assembler and the reference catalogue. The VLC module calls read() in a loop
// and gets back whole access units, which is exactly what a packetizer wants.

#ifndef VISOR_CAPI_H
#define VISOR_CAPI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct visor_session visor_session;

typedef struct {
    const char *host;                /* NULL -> "192.168.60.2" */
    uint16_t port;                   /* 0    -> 9100 */
    int connect_timeout_ms;          /* 0    -> 3000 */
    int read_timeout_ms;             /* 0    -> 1500 */
    int receive_buffer_bytes;        /* 0    -> 4 MiB */
    const char *reference_folder;    /* NULL -> no reference catalogue */
    int prepend_reference_sets;      /* 1: if the wire has not supplied parameter
                                      *    sets yet and a reference matches the
                                      *    detected format, emit them once.
                                      *    Read docs/IFRAME_ANALYSIS.md first. */
    int drop_until_keyframe;         /* 1: discard access units until the first
                                      *    IRAP picture. The aircraft uses GDR,
                                      *    so this can discard for a long time
                                      *    or forever: see docs/PROTOCOL.md. */
} visor_config;

typedef enum {
    VISOR_OK = 0,
    VISOR_TIMEOUT = 1,      /* nothing arrived within read_timeout_ms; retry */
    VISOR_EOF = 2,          /* peer closed: stream stopped, or another client took the slot */
    VISOR_ERROR = 3
} visor_status;

typedef struct {
    int codec;                  /* 0 unknown, 1 h264, 2 h265 */
    unsigned width, height;
    unsigned bit_depth;
    unsigned chroma_format_idc;
    unsigned profile_idc, level_idc;
    int format_changed;         /* set once when the format first appears or changes */
} visor_format;

typedef struct {
    uint64_t bytes_received;
    uint64_t access_units;
    uint64_t keyframes;
    uint64_t nals;
    uint64_t dropped_access_units;
    double bitrate_bps;
    int transport_state;        /* matches visor::TransportState */
    int have_parameter_sets;
    uint64_t repeated_access_units; /* Consecutive byte-identical pictures. */
} visor_stats;

/* Lifecycle. open() does not block beyond connect_timeout_ms. */
visor_session *visor_open(const visor_config *config, char *error, size_t error_size);
void visor_close(visor_session *session);

/* Next complete access unit.
 *  VISOR_OK      data and size point into session-owned memory, valid until
 *                the next call; keyframe says whether it is an IRAP picture.
 *  VISOR_TIMEOUT nothing yet; the socket is still good. Call again.
 *  VISOR_EOF     the peer closed.
 *  VISOR_ERROR   see error.
 */
visor_status visor_read(visor_session *session, const uint8_t **data, size_t *size,
                        int *keyframe, char *error, size_t error_size);

/* Parameter sets for es_format_t extradata, Annex B framed. Returns 0 until
 * they are known. Prefers the wire's own sets; falls back to a reference file
 * only when prepend_reference_sets was requested. */
int visor_parameter_sets(visor_session *session, const uint8_t **data, size_t *size);

int visor_get_format(visor_session *session, visor_format *format);
void visor_get_stats(visor_session *session, visor_stats *stats);

/* Ask a blocked reader to return. Safe from another thread. */
void visor_cancel(visor_session *session);

#ifdef __cplusplus
}
#endif

#endif /* VISOR_CAPI_H */
