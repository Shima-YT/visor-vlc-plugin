// SPDX-License-Identifier: GPL-3.0-only
// The wl_strm reference pictures, as a catalogue the PC side can use.
//
// READ docs/IFRAME_ANALYSIS.md BEFORE USING THIS. These files are DJI's
// ON-DEVICE error-recovery pictures: the goggles' own libwl_codec inserts one
// when it has to rebuild a broken picture. They are NOT a PC-side "prime the
// decoder and get instant video" mechanism, and measurement shows they are not
// a substitute for the live stream's own parameter sets (see the midstream
// experiment in docs/IFRAME_ANALYSIS.md).
//
// They ARE useful here for three things:
//   1. decoder self-test fixtures: 43 known-good single-IDR bitstreams
//      covering every codec, resolution and bit depth the aircraft can send;
//   2. es_format_t extradata when the wire has not yet delivered parameter
//      sets for a known mode, as a stop-gap before the real sets arrive;
//   3. a catalogue of what modes exist at all.
//
// Preferred source of parameter sets, in order:
//   a. the sets the goggles send on connect (they cache and replay them);
//   b. the sets seen later in the live stream (they repeat);
//   c. these files, matched on codec + resolution + bit depth.

#ifndef VISOR_REFERENCES_H
#define VISOR_REFERENCES_H

#include "visor/annexb.h"

#include <optional>
#include <string>
#include <vector>

namespace visor {

struct ReferenceFile {
    std::string path;
    std::string name;
    Codec codec = Codec::Unknown;
    unsigned width = 0;
    unsigned height = 0;
    unsigned bit_depth = 8;
    int venc = -1;          // encoder variant from the file name, -1 if absent
    int ver = -1;
    bool parsed = false;    // an SPS decoded and agreed with the file name
};

// Scan a folder of wl_i_*.bin files. Each file's name is parsed for the
// declared codec/size/variant AND its SPS is decoded; `parsed` records whether
// the two agree. Files that do not parse are still listed, with parsed=false.
std::vector<ReferenceFile> load_reference_catalog(const std::string &folder);

// Best match for a stream format. Preference order: exact codec+size+bit depth,
// then the venc variant if given, then the lowest file name for determinism.
// Returns nothing when no file matches; callers must cope with that, since the
// aircraft can use a mode the reference set does not cover.
std::optional<ReferenceFile> match_reference(const std::vector<ReferenceFile> &catalog,
                                             const Format &format, int venc = -1);

// Read a reference file and return just its parameter sets, Annex B framed,
// in VPS/SPS/PPS order, with the surrounding filler and padding removed.
// This is what you would hand to a decoder as extradata.
std::optional<std::vector<uint8_t>> reference_parameter_sets(const ReferenceFile &file);

// Read a reference file whole, minus the leading/trailing filler NALs and zero
// padding that exist only for the on-device insertion path. The result is a
// self-contained single-IDR Annex B stream suitable for a decoder self-test.
std::optional<std::vector<uint8_t>> reference_bitstream(const ReferenceFile &file);

} // namespace visor

#endif // VISOR_REFERENCES_H
