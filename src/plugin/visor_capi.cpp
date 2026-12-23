// SPDX-License-Identifier: GPL-3.0-only
#include "visor/capi.h"

#include "visor/annexb.h"
#include "visor/references.h"
#include "visor/transport.h"

#include <cstring>
#include <deque>
#include <string>
#include <vector>

using namespace visor;

namespace {

void copy_error(char *out, size_t size, const std::string &text) {
    if (!out || size == 0) return;
#if defined(_WIN32)
    strncpy_s(out, size, text.c_str(), _TRUNCATE);
#else
    std::strncpy(out, text.c_str(), size - 1);
    out[size - 1] = '\0';
#endif
}

int codec_to_int(Codec codec) {
    return codec == Codec::H264 ? 1 : codec == Codec::H265 ? 2 : 0;
}

// The goggles can change codec without closing the connection. These header
// bytes are not used by the other codec, and the SPS must also decode.
Codec codec_change(const Nal &nal, Codec current) {
    const auto &bytes = nal.bytes;
    if (bytes.size() < 3) return Codec::Unknown;
    if (current == Codec::H264 && bytes[0] == 0x42 && bytes[1] == 0x01
        && parse_sps_h265(bytes.data(), bytes.size()))
        return Codec::H265;
    if (current == Codec::H265 && (bytes[0] == 0x67 || bytes[0] == 0x47 || bytes[0] == 0x27)
        && parse_sps_h264(bytes.data(), bytes.size()))
        return Codec::H264;
    return Codec::Unknown;
}

Nal reread(const std::vector<uint8_t> &bytes, Codec codec) {
    std::vector<uint8_t> framed{0x00, 0x00, 0x01};
    framed.insert(framed.end(), bytes.begin(), bytes.end());
    return split_annexb(framed.data(), framed.size(), codec).front();
}

} // namespace

struct visor_session {
    TransportConfig transport_config;
    TcpSource source;
    Splitter splitter;
    AccessUnitAssembler assembler;
    std::vector<ReferenceFile> catalog;

    std::deque<std::pair<std::vector<uint8_t>, bool>> ready;  // au, keyframe
    std::vector<uint8_t> current;    // handed out to the caller, kept alive
    std::vector<uint8_t> codec_probe;
    std::vector<uint8_t> previous_vps;  // HEVC VPS seen while decoding H.264
    std::vector<uint8_t> extradata;  // parameter sets we report

    bool prepend_reference_sets = false;
    bool drop_until_keyframe = false;
    bool seen_keyframe = false;
    bool reference_sets_emitted = false;
    uint64_t dropped = 0;
    uint64_t repeated = 0;
    std::vector<uint8_t> buffer = std::vector<uint8_t>(256 * 1024);
};

visor_session *visor_open(const visor_config *config, char *error, size_t error_size) {
    auto *session = new (std::nothrow) visor_session();
    if (!session) {
        copy_error(error, error_size, "out of memory");
        return nullptr;
    }

    TransportConfig transport;
    if (config) {
        if (config->host && *config->host) transport.host = config->host;
        if (config->port) transport.port = config->port;
        if (config->connect_timeout_ms > 0) transport.connect_timeout_ms = config->connect_timeout_ms;
        if (config->read_timeout_ms > 0) transport.read_timeout_ms = config->read_timeout_ms;
        if (config->receive_buffer_bytes > 0) transport.receive_buffer_bytes = config->receive_buffer_bytes;
        session->prepend_reference_sets = config->prepend_reference_sets != 0;
        session->drop_until_keyframe = config->drop_until_keyframe != 0;
        if (config->reference_folder && *config->reference_folder)
            session->catalog = load_reference_catalog(config->reference_folder);
    }
    session->transport_config = transport;

    std::string message;
    if (!session->source.open(transport, &message)) {
        copy_error(error, error_size, message);
        delete session;
        return nullptr;
    }
    copy_error(error, error_size, "");
    return session;
}

void visor_close(visor_session *session) {
    if (!session) return;
    session->source.close();
    delete session;
}

void visor_cancel(visor_session *session) {
    if (session) session->source.cancel();
}

visor_status visor_read(visor_session *session, const uint8_t **data, size_t *size,
                        int *keyframe, char *error, size_t error_size) {
    if (!session || !data || !size) return VISOR_ERROR;
    copy_error(error, error_size, "");

    auto deliver = [&]() -> bool {
        while (!session->ready.empty()) {
            auto &front = session->ready.front();
            const bool key = front.second;
            if (session->drop_until_keyframe && !session->seen_keyframe && !key) {
                ++session->dropped;
                session->ready.pop_front();
                continue;
            }
            if (key) session->seen_keyframe = true;
            if (session->current == front.first) ++session->repeated;
            session->current.swap(front.first);
            session->ready.pop_front();
            *data = session->current.data();
            *size = session->current.size();
            if (keyframe) *keyframe = key ? 1 : 0;
            return true;
        }
        return false;
    };

    if (deliver()) return VISOR_OK;

    auto sink = [session](const std::vector<uint8_t> &au, bool key) {
        session->ready.emplace_back(au, key);
    };

    for (;;) {
        std::string message;
        const long got = session->source.read(session->buffer.data(),
                                              session->buffer.size(), &message);
        if (got < 0) {
            const bool closed = message == "peer closed the connection";
            copy_error(error, error_size, message);
            return closed ? VISOR_EOF : VISOR_ERROR;
        }
        if (got == 0) return VISOR_TIMEOUT;

        const uint8_t *chunk = session->buffer.data();
        size_t chunk_size = static_cast<size_t>(got);
        if (session->splitter.codec() == Codec::Unknown) {
            // TCP can split the initial start codes and SPS across reads.
            // Keep nearby bytes until we can classify and replay the bootstrap.
            auto &probe = session->codec_probe;
            probe.insert(probe.end(), chunk, chunk + chunk_size);
            const Codec detected = detect_codec(probe.data(), probe.size());
            if (detected == Codec::Unknown) {
                constexpr size_t probe_tail_size = 4096;
                if (probe.size() > probe_tail_size)
                    probe.erase(probe.begin(), probe.end() - probe_tail_size);
                continue;
            }
            session->splitter.set_codec(detected);
            chunk = probe.data();
            chunk_size = probe.size();
        }

        session->splitter.feed(chunk, chunk_size, [session, &sink](const Nal &nal) {
            const Codec changed = codec_change(nal, session->splitter.codec());
            if (changed == Codec::Unknown) {
                if (nal.codec == Codec::H264 && nal.bytes.size() > 2
                    && nal.bytes[0] == 0x40 && nal.bytes[1] == 0x01) {
                    session->previous_vps = nal.bytes;
                    return;
                }
                session->assembler.add(nal, sink);
                return;
            }
            session->splitter.set_codec(changed);
            session->assembler = AccessUnitAssembler();
            session->ready.clear();
            session->extradata.clear();
            session->seen_keyframe = false;
            if (changed == Codec::H265 && !session->previous_vps.empty())
                session->assembler.add(reread(session->previous_vps, changed), sink);
            session->previous_vps.clear();
            session->assembler.add(reread(nal.bytes, changed), sink);
        });
        session->codec_probe.clear();

        // Once a format is known, settle the extradata we will report.
        if (session->assembler.have_parameter_sets()) {
            session->extradata = session->assembler.parameter_sets();
        } else if (session->prepend_reference_sets && !session->reference_sets_emitted) {
            if (const auto &format = session->assembler.format()) {
                if (const auto match = match_reference(session->catalog, *format)) {
                    if (auto sets = reference_parameter_sets(*match)) {
                        session->extradata = std::move(*sets);
                        session->reference_sets_emitted = true;
                    }
                }
            }
        }

        if (deliver()) return VISOR_OK;
    }
}

int visor_parameter_sets(visor_session *session, const uint8_t **data, size_t *size) {
    if (!session || session->extradata.empty()) return 0;
    if (data) *data = session->extradata.data();
    if (size) *size = session->extradata.size();
    return 1;
}

int visor_get_format(visor_session *session, visor_format *format) {
    if (!session || !format) return 0;
    const auto &found = session->assembler.format();
    if (!found) return 0;
    format->codec = codec_to_int(found->codec);
    format->width = found->width;
    format->height = found->height;
    format->bit_depth = found->bit_depth_luma;
    format->chroma_format_idc = found->chroma_format_idc;
    format->profile_idc = found->profile_idc;
    format->level_idc = found->level_idc;
    format->format_changed = session->assembler.format_changed() ? 1 : 0;
    session->assembler.clear_format_changed();
    return 1;
}

void visor_get_stats(visor_session *session, visor_stats *stats) {
    if (!session || !stats) return;
    std::memset(stats, 0, sizeof *stats);
    stats->bytes_received = session->source.bytes_received();
    stats->access_units = session->assembler.access_units();
    stats->keyframes = session->assembler.keyframes();
    stats->nals = session->splitter.nals_emitted();
    stats->dropped_access_units = session->dropped;
    stats->bitrate_bps = session->source.bitrate_bps();
    stats->transport_state = static_cast<int>(session->source.state());
    stats->have_parameter_sets = session->assembler.have_parameter_sets() ? 1 : 0;
    stats->repeated_access_units = session->repeated;
}
