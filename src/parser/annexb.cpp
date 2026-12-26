// SPDX-License-Identifier: GPL-3.0-only
#include "visor/annexb.h"

#include <algorithm>
#include <cstring>
#include <sstream>
#include <stdexcept>

namespace visor {
namespace {

// Bit reader over RBSP. Throws on overrun so a malformed parameter set is
// rejected rather than producing a bogus resolution.
class Bits {
public:
    Bits(const uint8_t *data, size_t size) : data_(data), size_(size) {}

    uint32_t u(unsigned count) {
        if (count > 32 || pos_ + count > size_ * 8) throw std::out_of_range("bitstream");
        uint32_t value = 0;
        for (unsigned i = 0; i < count; ++i) {
            const uint8_t byte = data_[pos_ >> 3];
            value = (value << 1) | ((byte >> (7 - (pos_ & 7))) & 1u);
            ++pos_;
        }
        return value;
    }
    uint32_t ue() {
        unsigned zeros = 0;
        while (u(1) == 0) {
            if (++zeros > 31) throw std::out_of_range("exp-golomb");
        }
        return zeros ? ((1u << zeros) - 1u + u(zeros)) : 0u;
    }
    int32_t se() {
        const uint32_t value = ue();
        return (value & 1) ? static_cast<int32_t>((value + 1) / 2)
                           : -static_cast<int32_t>(value / 2);
    }

private:
    const uint8_t *data_;
    size_t size_;
    size_t pos_ = 0;
};

void skip_scaling_list_h264(Bits &bits, unsigned size) {
    int last = 8, next = 8;
    for (unsigned i = 0; i < size; ++i) {
        if (next) next = (last + bits.se() + 256) % 256;
        last = next ? next : last;
    }
}

void skip_profile_tier_level(Bits &bits, unsigned max_sub_layers_minus1, Format &format) {
    bits.u(2);                                  // general_profile_space
    bits.u(1);                                  // general_tier_flag
    format.profile_idc = bits.u(5);
    bits.u(32);                                 // compatibility flags
    bits.u(32);                                 // constraint flags, part 1
    bits.u(16);                                 // constraint flags, part 2
    format.level_idc = bits.u(8);
    std::vector<uint8_t> profile_present(max_sub_layers_minus1);
    std::vector<uint8_t> level_present(max_sub_layers_minus1);
    for (unsigned i = 0; i < max_sub_layers_minus1; ++i) {
        profile_present[i] = static_cast<uint8_t>(bits.u(1));
        level_present[i] = static_cast<uint8_t>(bits.u(1));
    }
    if (max_sub_layers_minus1)
        for (unsigned i = max_sub_layers_minus1; i < 8; ++i) bits.u(2);
    for (unsigned i = 0; i < max_sub_layers_minus1; ++i) {
        if (profile_present[i]) { bits.u(32); bits.u(32); bits.u(16); bits.u(8); }
        if (level_present[i]) bits.u(8);
    }
}

constexpr unsigned kH264Filler = 12;
constexpr unsigned kH265Filler = 38;

} // namespace

const char *codec_name(Codec codec) {
    switch (codec) {
    case Codec::H264: return "h264";
    case Codec::H265: return "h265";
    default: return "unknown";
    }
}

bool Format::operator==(const Format &other) const {
    return codec == other.codec && width == other.width && height == other.height
        && bit_depth_luma == other.bit_depth_luma
        && chroma_format_idc == other.chroma_format_idc;
}

std::string Format::describe() const {
    std::ostringstream out;
    out << codec_name(codec) << ' ' << width << 'x' << height
        << ' ' << bit_depth_luma << "-bit";
    if (coded_width != width || coded_height != height)
        out << " (coded " << coded_width << 'x' << coded_height << ')';
    out << " profile " << profile_idc << " level " << level_idc;
    return out.str();
}

// ---------------------------------------------------------------- NAL kinds

bool Nal::is_parameter_set() const {
    if (codec == Codec::H265) return type == 32 || type == 33 || type == 34;
    return type == 7 || type == 8 || type == 13 || type == 15;
}

bool Nal::is_slice() const {
    if (codec == Codec::H265) return type <= 21;
    return type == 1 || type == 2 || type == 3 || type == 4 || type == 5 || type == 19;
}

bool Nal::is_irap() const {
    if (codec == Codec::H265) return type >= 16 && type <= 21;
    return type == 5;
}

bool Nal::is_first_slice_in_picture() const {
    if (!is_slice()) return false;
    if (codec == Codec::H265) {
        // slice_segment_header() begins with first_slice_segment_in_pic_flag.
        // The two NAL header bytes come first. No emulation prevention can
        // affect the very first payload byte.
        return bytes.size() > 2 && (bytes[2] & 0x80) != 0;
    }
    // H.264: first_mb_in_slice is the leading ue(v). It is zero - that is, a
    // leading '1' bit - exactly when the slice starts a new picture.
    if (bytes.size() < 2) return false;
    const auto payload = to_rbsp(bytes.data() + 1, std::min<size_t>(bytes.size() - 1, 8));
    return !payload.empty() && (payload[0] & 0x80) != 0;
}

bool Nal::starts_access_unit() const {
    // Only things that genuinely begin a new access unit. A slice does so only
    // when it is the first slice of its picture; otherwise a 5-slice picture
    // would be split into five access units.
    if (is_slice()) return is_first_slice_in_picture();
    if (codec == Codec::H265) return type == 35 || type == 39 || is_parameter_set();
    return type == 9 || type == 6 || is_parameter_set();
}

const char *Nal::type_name() const {
    if (codec == Codec::H265) {
        switch (type) {
        case 19: case 20: return "IDR";
        case 21: return "CRA";
        case 16: case 17: case 18: return "BLA";
        case 32: return "VPS";
        case 33: return "SPS";
        case 34: return "PPS";
        case 35: return "AUD";
        case 38: return "filler";
        case 39: return "prefix SEI";
        case 40: return "suffix SEI";
        default: return type <= 21 ? "slice" : "other";
        }
    }
    switch (type) {
    case 1: return "non-IDR slice";
    case 5: return "IDR slice";
    case 6: return "SEI";
    case 7: return "SPS";
    case 8: return "PPS";
    case 9: return "AUD";
    case 12: return "filler";
    default: return "other";
    }
}

// ---------------------------------------------------------------- RBSP / SPS

std::vector<uint8_t> to_rbsp(const uint8_t *data, size_t size) {
    std::vector<uint8_t> out;
    out.reserve(size);
    unsigned zeros = 0;
    for (size_t i = 0; i < size; ++i) {
        const uint8_t byte = data[i];
        if (zeros >= 2 && byte == 0x03) { zeros = 0; continue; }
        out.push_back(byte);
        zeros = byte == 0 ? zeros + 1 : 0;
    }
    return out;
}

std::optional<Format> parse_sps_h264(const uint8_t *data, size_t size) {
    if (size < 2) return std::nullopt;
    const auto rbsp = to_rbsp(data + 1, size - 1);
    try {
        Bits bits(rbsp.data(), rbsp.size());
        Format format;
        format.codec = Codec::H264;
        format.profile_idc = bits.u(8);
        bits.u(8);                              // constraint flags + reserved
        format.level_idc = bits.u(8);
        bits.ue();                              // seq_parameter_set_id
        unsigned chroma = 1;
        if (format.profile_idc == 100 || format.profile_idc == 110 || format.profile_idc == 122
            || format.profile_idc == 244 || format.profile_idc == 44 || format.profile_idc == 83
            || format.profile_idc == 86 || format.profile_idc == 118 || format.profile_idc == 128
            || format.profile_idc == 138 || format.profile_idc == 139 || format.profile_idc == 134
            || format.profile_idc == 135) {
            chroma = bits.ue();
            if (chroma == 3) bits.u(1);         // separate_colour_plane_flag
            format.bit_depth_luma = bits.ue() + 8;
            format.bit_depth_chroma = bits.ue() + 8;
            bits.u(1);                          // qpprime_y_zero_transform_bypass_flag
            if (bits.u(1)) {                    // seq_scaling_matrix_present_flag
                const unsigned count = chroma != 3 ? 8u : 12u;
                for (unsigned i = 0; i < count; ++i)
                    if (bits.u(1)) skip_scaling_list_h264(bits, i < 6 ? 16 : 64);
            }
        }
        format.chroma_format_idc = chroma;
        bits.ue();                              // log2_max_frame_num_minus4
        const unsigned poc_type = bits.ue();
        if (poc_type == 0) {
            bits.ue();
        } else if (poc_type == 1) {
            bits.u(1); bits.se(); bits.se();
            const unsigned cycle = bits.ue();
            for (unsigned i = 0; i < cycle; ++i) bits.se();
        }
        bits.ue();                              // max_num_ref_frames
        bits.u(1);                              // gaps_in_frame_num_value_allowed_flag
        const unsigned width_mbs = bits.ue() + 1;
        const unsigned height_map = bits.ue() + 1;
        const unsigned frame_mbs_only = bits.u(1);
        if (!frame_mbs_only) bits.u(1);         // mb_adaptive_frame_field_flag
        bits.u(1);                              // direct_8x8_inference_flag
        unsigned crop[4] = {0, 0, 0, 0};
        if (bits.u(1))                          // frame_cropping_flag
            for (unsigned &value : crop) value = bits.ue();

        format.coded_width = width_mbs * 16;
        format.coded_height = (2 - frame_mbs_only) * height_map * 16;
        const unsigned sub_w = (chroma == 1 || chroma == 2) ? 2 : 1;
        const unsigned sub_h = (chroma == 1) ? 2 : 1;
        const unsigned unit_x = chroma == 0 ? 1 : sub_w;
        const unsigned unit_y = (chroma == 0 ? 1 : sub_h) * (2 - frame_mbs_only);
        if (unit_x * (crop[0] + crop[1]) >= format.coded_width) return std::nullopt;
        if (unit_y * (crop[2] + crop[3]) >= format.coded_height) return std::nullopt;
        format.width = format.coded_width - unit_x * (crop[0] + crop[1]);
        format.height = format.coded_height - unit_y * (crop[2] + crop[3]);
        return format.valid() ? std::optional<Format>(format) : std::nullopt;
    } catch (const std::exception &) {
        return std::nullopt;
    }
}

std::optional<Format> parse_sps_h265(const uint8_t *data, size_t size) {
    if (size < 3) return std::nullopt;
    const auto rbsp = to_rbsp(data + 2, size - 2);
    try {
        Bits bits(rbsp.data(), rbsp.size());
        Format format;
        format.codec = Codec::H265;
        bits.u(4);                              // sps_video_parameter_set_id
        const unsigned max_sub = bits.u(3);
        bits.u(1);                              // sps_temporal_id_nesting_flag
        skip_profile_tier_level(bits, max_sub, format);
        bits.ue();                              // sps_seq_parameter_set_id
        const unsigned chroma = bits.ue();
        if (chroma == 3) bits.u(1);             // separate_colour_plane_flag
        format.chroma_format_idc = chroma;
        format.coded_width = bits.ue();
        format.coded_height = bits.ue();
        unsigned crop[4] = {0, 0, 0, 0};
        if (bits.u(1))                          // conformance_window_flag
            for (unsigned &value : crop) value = bits.ue();
        format.bit_depth_luma = bits.ue() + 8;
        format.bit_depth_chroma = bits.ue() + 8;

        const unsigned sub_w = (chroma == 1 || chroma == 2) ? 2 : 1;
        const unsigned sub_h = (chroma == 1) ? 2 : 1;
        if (sub_w * (crop[0] + crop[1]) >= format.coded_width) return std::nullopt;
        if (sub_h * (crop[2] + crop[3]) >= format.coded_height) return std::nullopt;
        format.width = format.coded_width - sub_w * (crop[0] + crop[1]);
        format.height = format.coded_height - sub_h * (crop[2] + crop[3]);
        return format.valid() ? std::optional<Format>(format) : std::nullopt;
    } catch (const std::exception &) {
        return std::nullopt;
    }
}

// ---------------------------------------------------------------- detection

Codec detect_codec(const uint8_t *data, size_t size) {
    // Score both readings by whether an SPS actually decodes. Counting type
    // bytes is unreliable: an HEVC IDR_N_LP (type 20) has first byte 0x28 and
    // 0x28 & 0x1f == 8, which reads as an H.264 PPS.
    unsigned h264 = 0, h265 = 0;
    for (const Nal &nal : split_annexb(data, size, Codec::Unknown)) {
        if (nal.bytes.empty() || (nal.bytes[0] & 0x80)) continue;
        const unsigned t265 = (nal.bytes[0] >> 1) & 0x3F;
        const unsigned t264 = nal.bytes[0] & 0x1F;
        if (t265 == 33 && parse_sps_h265(nal.bytes.data(), nal.bytes.size())) ++h265;
        if (t264 == 7 && parse_sps_h264(nal.bytes.data(), nal.bytes.size())) ++h264;
    }
    if (!h264 && !h265) return Codec::Unknown;
    return h265 >= h264 ? Codec::H265 : Codec::H264;
}

// ---------------------------------------------------------------- splitting

static void fill_header(Nal &nal, Codec codec) {
    nal.codec = codec;
    if (nal.bytes.empty()) return;
    if (codec == Codec::H265) {
        nal.type = (nal.bytes[0] >> 1) & 0x3F;
        if (nal.bytes.size() > 1) {
            nal.layer_id = ((nal.bytes[0] & 1u) << 5) | (nal.bytes[1] >> 3);
            nal.temporal_id = (nal.bytes[1] & 7u) ? (nal.bytes[1] & 7u) - 1u : 0u;
        }
    } else {
        nal.type = nal.bytes[0] & 0x1F;
        nal.ref_idc = (nal.bytes[0] >> 5) & 3u;
    }
}

std::vector<Nal> split_annexb(const uint8_t *data, size_t size, Codec codec) {
    std::vector<Nal> out;
    Splitter splitter(codec);
    splitter.feed(data, size, [&out](const Nal &nal) { out.push_back(nal); });
    splitter.flush([&out](const Nal &nal) { out.push_back(nal); });
    return out;
}

void Splitter::reset() {
    pending_.clear();
    in_nal_ = false;
    zeros_ = 0;
}

void Splitter::emit(const Sink &sink) {
    if (!in_nal_ || pending_.empty()) {
        pending_.clear();
        return;
    }
    Nal nal;
    nal.bytes.swap(pending_);
    fill_header(nal, codec_);
    ++nals_emitted_;
    sink(nal);
}

void Splitter::feed(const uint8_t *data, size_t size, const Sink &sink) {
    bytes_seen_ += size;
    for (size_t i = 0; i < size; ++i) {
        const uint8_t byte = data[i];
        if (byte == 0) {
            ++zeros_;
            continue;
        }
        if (byte == 1 && zeros_ >= 2) {
            // Start code. Zeros beyond the two or three that belong to it are
            // trailing bytes of the NAL that just ended.
            if (in_nal_) {
                const unsigned trailing = zeros_ > 3 ? zeros_ - 3 : 0;
                for (unsigned z = 0; z < trailing; ++z) pending_.push_back(0);
                emit(sink);
            } else {
                discarded_ += zeros_;   // leading garbage before the first NAL
            }
            in_nal_ = true;
            zeros_ = 0;
            continue;
        }
        // Not a start code: the held-back zeros belong to the current NAL.
        if (in_nal_) {
            for (unsigned z = 0; z < zeros_; ++z) pending_.push_back(0);
            pending_.push_back(byte);
        } else {
            discarded_ += zeros_ + 1;
        }
        zeros_ = 0;
    }
}

void Splitter::flush(const Sink &sink) {
    if (in_nal_) {
        for (unsigned z = 0; z < zeros_; ++z) pending_.push_back(0);
        emit(sink);
    }
    zeros_ = 0;
    in_nal_ = false;
}

// ---------------------------------------------------------- access units

void AccessUnitAssembler::reset() {
    current_.clear();
    current_has_slice_ = false;
    current_is_irap_ = false;
}

void AccessUnitAssembler::rebuild_parameter_sets() {
    parameter_sets_.clear();
    for (const auto *part : {&vps_, &sps_, &pps_})
        parameter_sets_.insert(parameter_sets_.end(), part->begin(), part->end());
}

void AccessUnitAssembler::add(const Nal &nal, const Sink &sink) {
    if (nal.codec != Codec::Unknown) codec_ = nal.codec;

    // Drop filler: it is padding for the device's own transport and only wastes
    // bandwidth downstream. Everything else is forwarded verbatim.
    const unsigned filler = codec_ == Codec::H265 ? kH265Filler : kH264Filler;
    if (nal.type == filler) return;

    if (current_has_slice_ && nal.starts_access_unit()) {
        flush(sink);
    }

    std::vector<uint8_t> framed;
    framed.reserve(nal.bytes.size() + 4);
    framed.insert(framed.end(), {0x00, 0x00, 0x00, 0x01});
    framed.insert(framed.end(), nal.bytes.begin(), nal.bytes.end());

    if (nal.is_parameter_set()) {
        const bool h265 = nal.codec == Codec::H265;
        if (h265 ? nal.type == 32 : false) {
            vps_ = framed;
        } else if (h265 ? nal.type == 33 : nal.type == 7) {
            sps_ = framed;
            if (auto parsed = h265 ? parse_sps_h265(nal.bytes.data(), nal.bytes.size())
                                   : parse_sps_h264(nal.bytes.data(), nal.bytes.size())) {
                if (!format_ || *format_ != *parsed) format_changed_ = true;
                format_ = parsed;
            }
        } else if (h265 ? nal.type == 34 : nal.type == 8) {
            pps_ = framed;
        }
        rebuild_parameter_sets();
    }

    if (nal.is_slice()) {
        current_has_slice_ = true;
        if (nal.is_irap()) current_is_irap_ = true;
    }
    current_.insert(current_.end(), framed.begin(), framed.end());
}

void AccessUnitAssembler::flush(const Sink &sink) {
    if (current_.empty()) return;
    const bool keyframe = current_is_irap_;
    if (current_has_slice_) {
        ++access_units_;
        if (keyframe) ++keyframes_;
    }
    std::vector<uint8_t> out;
    out.swap(current_);
    const bool had_slice = current_has_slice_;
    current_has_slice_ = false;
    current_is_irap_ = false;
    if (had_slice) sink(out, keyframe);
    else { current_ = std::move(out); }   // parameter sets only: keep for the next AU
}

} // namespace visor
