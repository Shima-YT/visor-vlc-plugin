// SPDX-License-Identifier: GPL-3.0-only
#include "visor/references.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <regex>

namespace fs = std::filesystem;

namespace visor {
namespace {

std::vector<uint8_t> read_whole(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// wl_i_h265_1440x1080_venc4_ver0_bit10.bin
const std::regex &name_pattern() {
    static const std::regex pattern(
        R"(wl_i_(h264|h265)_(\d+)x(\d+)(?:_venc(\d+))?(?:_ver(\d+))?(?:_bit(\d+))?\.bin)");
    return pattern;
}

unsigned filler_type(Codec codec) { return codec == Codec::H265 ? 38u : 12u; }

} // namespace

std::vector<ReferenceFile> load_reference_catalog(const std::string &folder) {
    std::vector<ReferenceFile> catalog;
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) return catalog;

    for (const auto &entry : fs::directory_iterator(folder, ec)) {
        if (ec) break;
        if (!entry.is_regular_file()) continue;
        const std::string name = entry.path().filename().string();
        std::smatch found;
        if (!std::regex_match(name, found, name_pattern())) continue;

        ReferenceFile file;
        file.path = entry.path().string();
        file.name = name;
        file.codec = found[1] == "h265" ? Codec::H265 : Codec::H264;
        file.width = static_cast<unsigned>(std::stoul(found[2]));
        file.height = static_cast<unsigned>(std::stoul(found[3]));
        if (found[4].matched) file.venc = std::stoi(found[4]);
        if (found[5].matched) file.ver = std::stoi(found[5]);
        file.bit_depth = found[6].matched ? static_cast<unsigned>(std::stoul(found[6])) : 8u;

        // Do not trust the file name: decode the SPS and require agreement.
        const auto data = read_whole(file.path);
        if (!data.empty()) {
            const Codec detected = detect_codec(data.data(), data.size());
            for (const Nal &nal : split_annexb(data.data(), data.size(), detected)) {
                const bool is_sps = detected == Codec::H265 ? nal.type == 33 : nal.type == 7;
                if (!is_sps) continue;
                const auto format = detected == Codec::H265
                    ? parse_sps_h265(nal.bytes.data(), nal.bytes.size())
                    : parse_sps_h264(nal.bytes.data(), nal.bytes.size());
                if (format && format->width == file.width && format->height == file.height
                    && detected == file.codec) {
                    file.parsed = true;
                    file.bit_depth = format->bit_depth_luma;
                }
                break;
            }
        }
        catalog.push_back(std::move(file));
    }
    std::sort(catalog.begin(), catalog.end(),
              [](const ReferenceFile &a, const ReferenceFile &b) { return a.name < b.name; });
    return catalog;
}

std::optional<ReferenceFile> match_reference(const std::vector<ReferenceFile> &catalog,
                                             const Format &format, int venc) {
    const ReferenceFile *best = nullptr;
    int best_score = -1;
    for (const ReferenceFile &file : catalog) {
        if (file.codec != format.codec) continue;
        if (file.width != format.width || file.height != format.height) continue;
        if (file.bit_depth != format.bit_depth_luma) continue;
        int score = file.parsed ? 2 : 0;
        if (venc >= 0 && file.venc == venc) score += 4;
        else if (venc >= 0 && file.venc >= 0) score -= 1;
        if (score > best_score) {
            best_score = score;
            best = &file;
        }
    }
    if (!best) return std::nullopt;
    return *best;
}

std::optional<std::vector<uint8_t>> reference_parameter_sets(const ReferenceFile &file) {
    const auto data = read_whole(file.path);
    if (data.empty()) return std::nullopt;
    const Codec codec = detect_codec(data.data(), data.size());
    if (codec == Codec::Unknown) return std::nullopt;

    std::vector<uint8_t> vps, sps, pps;
    for (const Nal &nal : split_annexb(data.data(), data.size(), codec)) {
        if (!nal.is_parameter_set()) continue;
        std::vector<uint8_t> framed{0x00, 0x00, 0x00, 0x01};
        framed.insert(framed.end(), nal.bytes.begin(), nal.bytes.end());
        if (codec == Codec::H265) {
            if (nal.type == 32) vps = std::move(framed);
            else if (nal.type == 33) sps = std::move(framed);
            else if (nal.type == 34) pps = std::move(framed);
        } else {
            if (nal.type == 7) sps = std::move(framed);
            else if (nal.type == 8) pps = std::move(framed);
        }
    }
    if (sps.empty() || pps.empty()) return std::nullopt;

    std::vector<uint8_t> out;
    out.insert(out.end(), vps.begin(), vps.end());
    out.insert(out.end(), sps.begin(), sps.end());
    out.insert(out.end(), pps.begin(), pps.end());
    return out;
}

std::optional<std::vector<uint8_t>> reference_bitstream(const ReferenceFile &file) {
    const auto data = read_whole(file.path);
    if (data.empty()) return std::nullopt;
    const Codec codec = detect_codec(data.data(), data.size());
    if (codec == Codec::Unknown) return std::nullopt;

    // Drop the filler NALs and the zero padding: both exist only so the
    // on-device inserter can cut the file at the aircraft frame's header and
    // tail lengths without losing a parameter set. A PC decoder wants neither.
    const unsigned filler = filler_type(codec);
    std::vector<uint8_t> out;
    for (const Nal &nal : split_annexb(data.data(), data.size(), codec)) {
        if (nal.type == filler) continue;
        out.insert(out.end(), {0x00, 0x00, 0x00, 0x01});
        out.insert(out.end(), nal.bytes.begin(), nal.bytes.end());
    }
    if (out.empty()) return std::nullopt;
    return out;
}

} // namespace visor
