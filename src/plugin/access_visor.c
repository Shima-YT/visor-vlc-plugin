// SPDX-License-Identifier: GPL-3.0-only
/*
 * VLC access-demux module for the Visor / DJI Goggles raw Annex B stream.
 * The core assembles complete pictures, including those sent during gradual
 * decoder refresh. Send them directly to VLC's decoder so the raw HEVC
 * packetizer cannot discard a late join while waiting for an intra picture.
 */

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif

/* stdio.h must precede vlc_fixups.h: its flockfile/getc_unlocked block uses FILE. */
#include <stdio.h>

/* vlc_fixups.h comes before the VLC headers: it pulls in winsock2.h (struct pollfd,
 * POLLIN) and declares the POSIX prototypes VLC's headers use. In a full VLC build
 * these come from config.h; standalone we include them directly. */
#include <vlc_fixups.h>
#include <vlc_common.h>
#include <vlc_plugin.h>
#include <vlc_demux.h>
#include <vlc_block.h>
#include <vlc_url.h>

#ifdef _WIN32
# include <windows.h>
#endif

#include "visor/capi.h"

#define VISOR_HOST_TEXT      N_("Goggles address")
#define VISOR_HOST_LONGTEXT  N_("IPv4 address the goggles' raw video service listens on. " \
                                "It is bound to the USB network link only; the default is " \
                                "192.168.60.2 and this PC must hold 192.168.60.1/24.")
#define VISOR_PORT_TEXT      N_("Port")
#define VISOR_REFS_TEXT      N_("Reference picture folder")
#define VISOR_REFS_LONGTEXT  N_("Folder of wl_strm wl_i_*.bin reference pictures. Used only " \
                                "as a source of parameter sets when the stream has not " \
                                "supplied any, and as decoder self-test material. Read " \
                                "docs/IFRAME_ANALYSIS.md before relying on it.")
#define VISOR_PREPEND_TEXT   N_("Use reference parameter sets")
#define VISOR_DROP_TEXT      N_("Wait for a keyframe before output")
#define VISOR_DROP_LONGTEXT  N_("Discard pictures until the first IRAP picture. The aircraft " \
                                "normally refreshes gradually (GDR) and may send no IRAP at " \
                                "all, so this can discard indefinitely. Off by default.")

static int  Open(vlc_object_t *);
static void Close(vlc_object_t *);

vlc_module_begin()
    set_shortname("Visor")
    set_description(N_("DJI Goggles raw video (Visor)"))
    set_category(CAT_INPUT)
    set_subcategory(SUBCAT_INPUT_ACCESS)
    set_capability("access_demux", 60)
    add_shortcut("visor")
    set_callbacks(Open, Close)

    add_string("visor-host", "192.168.60.2", VISOR_HOST_TEXT, VISOR_HOST_LONGTEXT, false)
    add_integer("visor-port", 9100, VISOR_PORT_TEXT, VISOR_PORT_TEXT, false)
    add_loadfile("visor-references", NULL, VISOR_REFS_TEXT, VISOR_REFS_LONGTEXT, false)
    add_bool("visor-prepend-reference-sets", false, VISOR_PREPEND_TEXT, VISOR_REFS_LONGTEXT, true)
    add_bool("visor-wait-keyframe", false, VISOR_DROP_TEXT, VISOR_DROP_LONGTEXT, true)
    add_integer("visor-read-timeout", 1500, N_("Read timeout (ms)"), NULL, true)
    add_integer_with_range("visor-fps", 0, 0, 240, N_("Frame rate override"),
                           N_("Zero measures the incoming picture rate automatically."), true)
vlc_module_end()

struct demux_sys_t {
    visor_session *session;
    es_out_id_t *video;
    int codec;
    unsigned fps;
    mtime_t last_pts;
    mtime_t frame_interval;
    mtime_t rate_start;
    mtime_t last_arrival;
    unsigned rate_frames;
    bool stalled;
    mtime_t next_report;
    uint64_t submitted;
};

static void UpdateCadence(demux_t *demux, mtime_t now)
{
    demux_sys_t *sys = demux->p_sys;
    if (sys->fps != 0)
        return;

    /* Measure completed pictures over a window, since TCP may deliver a burst
     * of pictures together. Start a fresh window after an interruption. */
    if (sys->rate_start == 0 || now - sys->last_arrival > INT64_C(250000)) {
        sys->rate_start = now;
        sys->rate_frames = 0;
        sys->last_arrival = now;
        return;
    }
    ++sys->rate_frames;
    if (now - sys->rate_start >= INT64_C(500000)) {
        const mtime_t measured = (now - sys->rate_start) / sys->rate_frames;
        sys->frame_interval = __MIN(INT64_C(1000000), __MAX(INT64_C(4166), measured));
        msg_Dbg(demux, "visor: measured %.1f fps", 1000000.0 / sys->frame_interval);
        sys->rate_start = now;
        sys->rate_frames = 0;
    }
    sys->last_arrival = now;
}

static int Demux(demux_t *demux)
{
    demux_sys_t *sys = demux->p_sys;
    const uint8_t *data = NULL;
    size_t size = 0;
    int keyframe = 0;
    char error[256] = {0};

    const visor_status status = visor_read(sys->session, &data, &size, &keyframe,
                                           error, sizeof error);
    const mtime_t now = mdate();
    if (now >= sys->next_report) {
        visor_stats stats;
        visor_get_stats(sys->session, &stats);
        msg_Dbg(demux, "visor: progress: %" PRIu64 " TCP bytes, %" PRIu64
                " complete pictures, %" PRIu64 " submitted to VLC, %" PRIu64
                " consecutive byte-identical pictures",
                stats.bytes_received, stats.access_units, sys->submitted,
                stats.repeated_access_units);
        sys->next_report = now + INT64_C(1000000);
    }
    switch (status) {
    case VISOR_OK:
        break;
    case VISOR_TIMEOUT:
        if (!sys->stalled) {
            msg_Warn(demux, "visor: waiting for the next complete picture");
            sys->stalled = true;
        }
        return VLC_DEMUXER_SUCCESS;
    case VISOR_EOF:
        msg_Info(demux, "visor: %s", error[0] ? error : "stream closed");
        return VLC_DEMUXER_EOF;
    default:
        msg_Err(demux, "visor: %s", error[0] ? error : "read failed");
        return VLC_DEMUXER_EGENERIC;
    }

    if (sys->stalled) {
        msg_Info(demux, "visor: pictures resumed");
        sys->stalled = false;
    }

    UpdateCadence(demux, now);

    visor_format format;
    if (!visor_get_format(sys->session, &format) ||
        (format.codec != 1 && format.codec != 2))
        return VLC_DEMUXER_SUCCESS;
    if (sys->video != NULL && format.codec != sys->codec) {
        msg_Info(demux, "visor: stream codec changed");
        es_out_Del(demux->out, sys->video);
        sys->video = NULL;
    }

    if (sys->video == NULL) {
        es_format_t es;
        es_format_Init(&es, VIDEO_ES, format.codec == 2 ? VLC_CODEC_HEVC : VLC_CODEC_H264);
        es.b_packetized = true;
        /* Let the decoder derive dimensions, cropping and pixel aspect
         * ratio from the in-band parameter sets, including later changes. */
        es.video.i_frame_rate = sys->fps;
        es.video.i_frame_rate_base = sys->fps != 0 ? 1 : 0;

        /* es_out_Add copies the format. The session owns the borrowed data. */
        const uint8_t *sets;
        size_t sets_size;
        if (visor_parameter_sets(sys->session, &sets, &sets_size)) {
            es.p_extra = (void *)sets;
            es.i_extra = (int)sets_size;
        }
        sys->video = es_out_Add(demux->out, &es);
        es.p_extra = NULL;
        es.i_extra = 0;
        es_format_Clean(&es);
        if (sys->video == NULL)
            return VLC_DEMUXER_EGENERIC;
        sys->codec = format.codec;
        msg_Info(demux, "visor: sending packetized %s %ux%u directly to VLC",
                 format.codec == 2 ? "HEVC" : "H.264", format.width, format.height);
    }

    block_t *block = block_Alloc(size);
    if (unlikely(block == NULL))
        return VLC_DEMUXER_EGENERIC;
    memcpy(block->p_buffer, data, size);
    if (keyframe)
        block->i_flags |= BLOCK_FLAG_TYPE_I;

    /* Separate pictures from one TCP burst without letting a temporary
     * cadence mismatch schedule an ever-growing queue into the future. */
    const mtime_t interval = sys->frame_interval;
    mtime_t pts = sys->last_pts == 0 ? now : sys->last_pts + interval;
    if (now - pts > 4 * interval)
        pts = now;
    pts = __MAX(sys->last_pts + 1, __MIN(pts, now + INT64_C(100000)));
    sys->last_pts = pts;
    block->i_dts = block->i_pts = pts;
    block->i_length = interval;
    es_out_SetPCR(demux->out, pts);
    if (es_out_Send(demux->out, sys->video, block) == VLC_SUCCESS)
        ++sys->submitted;
    return VLC_DEMUXER_SUCCESS;
}

static int Control(demux_t *demux, int query, va_list args)
{
    switch (query) {
    case DEMUX_CAN_SEEK:
    case DEMUX_CAN_PAUSE:
        *va_arg(args, bool *) = false;
        return VLC_SUCCESS;
    case DEMUX_CAN_CONTROL_PACE:
        /* The live camera controls input pace. Keep draining its TCP socket. */
        *va_arg(args, bool *) = false;
        return VLC_SUCCESS;
    case DEMUX_GET_PTS_DELAY:
        *va_arg(args, int64_t *) = INT64_C(1000)
            * var_InheritInteger(demux, "network-caching");
        return VLC_SUCCESS;
    default:
        return VLC_EGENERIC;
    }
}

/* The SDK's inline var_InheritString frees empty strings with the
 * plugin's CRT. Keep ownership of the VLC allocation until Open cleans up. */
static char *InheritString(vlc_object_t *object, const char *name)
{
    vlc_value_t value;
    if (var_Inherit(object, name, VLC_VAR_STRING, &value) != VLC_SUCCESS)
        return NULL;
    return value.psz_string;
}

static int Open(vlc_object_t *object)
{
    demux_t *demux = (demux_t *)object;

    demux_sys_t *sys = vlc_obj_calloc(object, 1, sizeof(*sys));
    if (unlikely(sys == NULL))
        return VLC_ENOMEM;

#ifdef _WIN32
    /* The Windows VLC 3 release frees these strings through msvcrt.dll.
     * Use that CRT for strings that cross the VLC plugin boundary. */
    HMODULE crt = GetModuleHandleW(L"msvcrt.dll");
    if (crt == NULL)
        return VLC_EGENERIC;
    void (__cdecl *vlc_free)(void *) = (void (__cdecl *)(void *))GetProcAddress(crt, "free");
    if (vlc_free == NULL)
        return VLC_EGENERIC;
#endif

    char *configured_host = InheritString(object, "visor-host");
    char *references = InheritString(object, "visor-references");
    const char *host = configured_host;
    int port = (int)var_InheritInteger(demux, "visor-port");
    vlc_url_t url = {0};
    char *uri = NULL;

    /* Keep the parsed host alive until visor_open has copied it. */
    const bool parse_url = demux->psz_location != NULL && demux->psz_location[0] != '\0';
    if (parse_url) {
        const size_t length = strlen(demux->psz_location);
        uri = malloc(sizeof("visor://") + length);
    }
    bool parsed = false;
    if (uri != NULL) {
        memcpy(uri, "visor://", sizeof("visor://") - 1);
        strcpy(uri + sizeof("visor://") - 1, demux->psz_location);
        parsed = vlc_UrlParse(&url, uri) == 0;
    }
    if (parsed) {
        if (url.psz_host != NULL && url.psz_host[0] != '\0')
            host = url.psz_host;
        if (url.i_port != 0)
            port = url.i_port;
    }

    visor_config config;
    memset(&config, 0, sizeof config);
    config.host = host;
    config.port = (uint16_t)port;
    config.read_timeout_ms = (int)var_InheritInteger(demux, "visor-read-timeout");
    config.reference_folder = references;
    config.prepend_reference_sets =
        var_InheritBool(demux, "visor-prepend-reference-sets") ? 1 : 0;
    config.drop_until_keyframe = var_InheritBool(demux, "visor-wait-keyframe") ? 1 : 0;

    char error[256];
    sys->session = visor_open(&config, error, sizeof error);
    if (sys->session == NULL)
        msg_Err(demux, "visor: cannot open %s:%d: %s", host ? host : "(null)", port,
                error[0] ? error : "unknown error");
    else
        msg_Info(demux, "visor: connected to %s:%d", host ? host : "(default)", port);

    if (uri != NULL)
        vlc_UrlClean(&url);
    free(uri);
#ifdef _WIN32
    vlc_free(configured_host);
    vlc_free(references);
#else
    free(configured_host);
    free(references);
#endif
    if (sys->session == NULL)
        return VLC_EGENERIC;

    const int64_t fps = var_InheritInteger(demux, "visor-fps");
    sys->fps = fps >= 1 && fps <= 240 ? (unsigned)fps : 0;
    sys->frame_interval = INT64_C(1000000) / (sys->fps != 0 ? sys->fps : 60);
    demux->p_sys = sys;
    demux->pf_demux = Demux;
    demux->pf_control = Control;

    return VLC_SUCCESS;
}

static void Close(vlc_object_t *object)
{
    demux_t *demux = (demux_t *)object;
    demux_sys_t *sys = demux->p_sys;
    if (sys == NULL)
        return;

    if (sys->video != NULL)
        es_out_Del(demux->out, sys->video);

    if (sys->session != NULL) {
        visor_stats stats;
        visor_get_stats(sys->session, &stats);
        msg_Info(demux,
                 "visor: %" PRIu64 " access units, %" PRIu64 " keyframes, "
                 "%" PRIu64 " bytes, %.1f Mbit/s, %" PRIu64 " dropped",
                 stats.access_units, stats.keyframes, stats.bytes_received,
                 stats.bitrate_bps / 1e6, stats.dropped_access_units);
        visor_cancel(sys->session);
        visor_close(sys->session);
        sys->session = NULL;
    }
}
