// SPDX-License-Identifier: GPL-3.0-only
// Annex B bitstream handling for the Visor / DJI Goggles raw video path.
//
// No VLC dependency: this half of the plugin is plain C++17 so it can be built
// and unit-tested on its own, and so the same code can be reused by the
// existing Windows viewer.
//
// What it does:
//   - finds NAL units in a byte stream that arrives in arbitrary TCP chunks,
//     including start codes split across a chunk boundary;
//   - identifies H.264 vs H.265 by parsing a candidate SPS, not by guessing
//     from type bytes (the two NAL headers alias - see nalscan.py);
//   - decodes enough of the SPS to report resolution, bit depth and chroma;
//   - groups NAL units into access units;
//   - caches the stream's own parameter sets so a decoder can be re-primed
//     after a reconnect without waiting for the next keyframe.

#ifndef VISOR_ANNEXB_H
#define VISOR_ANNEXB_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace visor {

enum class Codec { Unknown, H264, H265 };

const char *codec_name(Codec codec);

// One NAL unit, start code excluded.
struct Nal {
    Codec codec = Codec::Unknown;
    unsigned type = 0;          // nal_unit_type
    unsigned layer_id = 0;      // HEVC nuh_layer_id
    unsigned temporal_id = 0;   // HEVC nuh_temporal_id_plus1 - 1
    unsigned ref_idc = 0;       // H.264 nal_ref_idc
    std::vector<uint8_t> bytes; // header + payload, no start code

    bool is_parameter_set() const;
    bool is_slice() const;
    bool is_irap() const;        // IDR / CRA / BLA: a decoder may start here
    bool starts_access_unit() const;
    const char *type_name() const;

    // True when this slice is the first of a new picture:
    //   HEVC  first_slice_segment_in_pic_flag, the first bit of the slice header
    //   H.264 first_mb_in_slice == 0, the first ue(v) of the slice header
    // Measured need: a live O4 stream carries 5 slices per picture, so without
    // this every slice would become its own access unit.
    bool is_first_slice_in_picture() const;
};

// Picture geometry decoded from an SPS.
struct Format {
    Codec codec = Codec::Unknown;
    unsigned width = 0;          // after cropping / conformance window
    unsigned height = 0;
    unsigned coded_width = 0;
    unsigned coded_height = 0;
    unsigned bit_depth_luma = 8;
    unsigned bit_depth_chroma = 8;
    unsigned chroma_format_idc = 1;
    unsigned profile_idc = 0;
    unsigned level_idc = 0;

    bool valid() const { return width >= 16 && height >= 16 && width <= 8192 && height <= 8192; }
    bool operator==(const Format &other) const;
    bool operator!=(const Format &other) const { return !(*this == other); }
    std::string describe() const;
};

// Remove emulation-prevention bytes: 00 00 03 xx -> 00 00 xx.
std::vector<uint8_t> to_rbsp(const uint8_t *data, size_t size);

// Parse an SPS payload (header byte(s) included). Returns nothing if the
// syntax does not decode to a plausible picture size.
std::optional<Format> parse_sps_h264(const uint8_t *data, size_t size);
std::optional<Format> parse_sps_h265(const uint8_t *data, size_t size);

// Decide the codec of a complete buffer by parsing candidate parameter sets.
Codec detect_codec(const uint8_t *data, size_t size);

// Split a complete buffer into NAL units. Convenience for files and tests;
// the streaming path uses Splitter.
std::vector<Nal> split_annexb(const uint8_t *data, size_t size, Codec codec);

// Incremental splitter for a socket. Feed it whatever TCP hands you.
class Splitter {
public:
    using Sink = std::function<void(const Nal &)>;

    explicit Splitter(Codec codec = Codec::Unknown) : codec_(codec) {}

    // Feed bytes; the sink is called once per complete NAL unit. A NAL is
    // complete only when the next start code is seen, so there is always at
    // most one NAL of latency. Call flush() at end of stream.
    void feed(const uint8_t *data, size_t size, const Sink &sink);
    void flush(const Sink &sink);
    void reset();

    Codec codec() const { return codec_; }
    void set_codec(Codec codec) { codec_ = codec; }
    size_t pending() const { return pending_.size(); }
    uint64_t bytes_seen() const { return bytes_seen_; }
    uint64_t nals_emitted() const { return nals_emitted_; }
    uint64_t bytes_discarded_before_first_start_code() const { return discarded_; }

private:
    void emit(const Sink &sink);

    Codec codec_ = Codec::Unknown;
    std::vector<uint8_t> pending_;   // current NAL, start code excluded
    bool in_nal_ = false;
    unsigned zeros_ = 0;             // trailing zero bytes held back
    uint64_t bytes_seen_ = 0;
    uint64_t nals_emitted_ = 0;
    uint64_t discarded_ = 0;
};

// Collects NAL units into access units and keeps the stream's parameter sets.
//
// A new access unit starts at an AUD, at a parameter set that follows a slice,
// or at a slice whose first_slice_segment_in_pic_flag (HEVC) or
// first_mb_in_slice == 0 (H.264) says it begins a picture. That last test is
// not optional: a live O4 stream was measured at 4.98 slices per picture, so
// treating every slice as a boundary yields five access units per picture.
//
// Filler NALs are dropped. They exist only so the goggles' own on-device
// inserter can cut a reference file at the aircraft frame's header and tail
// lengths (see docs/IFRAME_ANALYSIS.md); downstream they are waste.
class AccessUnitAssembler {
public:
    using Sink = std::function<void(const std::vector<uint8_t> &au, bool keyframe)>;

    void add(const Nal &nal, const Sink &sink);
    void flush(const Sink &sink);
    void reset();

    Codec codec() const { return codec_; }
    const std::optional<Format> &format() const { return format_; }
    bool format_changed() const { return format_changed_; }
    void clear_format_changed() { format_changed_ = false; }

    // The stream's own parameter sets, as Annex B, in VPS/SPS/PPS order.
    // Empty until the stream has supplied them.
    const std::vector<uint8_t> &parameter_sets() const { return parameter_sets_; }
    bool have_parameter_sets() const { return !parameter_sets_.empty(); }

    uint64_t access_units() const { return access_units_; }
    uint64_t keyframes() const { return keyframes_; }

private:
    void rebuild_parameter_sets();

    Codec codec_ = Codec::Unknown;
    std::vector<uint8_t> current_;
    bool current_has_slice_ = false;
    bool current_is_irap_ = false;
    std::optional<Format> format_;
    bool format_changed_ = false;
    std::vector<uint8_t> vps_, sps_, pps_;   // latest of each, Annex B framed
    std::vector<uint8_t> parameter_sets_;
    uint64_t access_units_ = 0;
    uint64_t keyframes_ = 0;
};

} // namespace visor

#endif // VISOR_ANNEXB_H
