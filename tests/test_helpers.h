#pragma once

#include "mp4_builder.h"

#include <cstdint>
#include <vector>

namespace cmaf_test {

inline std::vector<uint8_t> iv8(uint64_t value) {
    std::vector<uint8_t> out(8);
    for (int i = 7; i >= 0; --i) {
        out[static_cast<std::size_t>(i)] = static_cast<uint8_t>(value & 0xFFu);
        value >>= 8;
    }
    return out;
}

inline std::vector<uint8_t> iv16(uint64_t high, uint64_t low) {
    std::vector<uint8_t> out(16);
    for (int i = 7; i >= 0; --i) {
        out[static_cast<std::size_t>(i)] = static_cast<uint8_t>(high & 0xFFu);
        high >>= 8;
        out[8 + static_cast<std::size_t>(i)] =
            static_cast<uint8_t>(low & 0xFFu);
        low >>= 8;
    }
    return out;
}

inline std::vector<uint8_t> kidByte(uint8_t value) {
    return std::vector<uint8_t>(16, value);
}

inline TrafSpec makeEncryptedTraf(
    uint32_t track_id,
    const std::vector<std::pair<uint32_t, std::vector<uint8_t>>>& samples,
    uint8_t iv_size = 8,
    bool subsamples = false) {
    TrafSpec traf;
    traf.tfhd.track_id = track_id;
    traf.tfhd.default_base_is_moof = true;

    TrunSpec trun;
    trun.flags = 0x000301;
    trun.data_offset = 0;
    SencSpec senc;
    senc.use_subsamples = subsamples;
    SaizSpec saiz;

    for (const auto& entry : samples) {
        uint32_t sample_size = entry.first;
        TrunSampleSpec sample;
        sample.size = sample_size;
        trun.samples.push_back(sample);

        SencSampleSpec senc_sample;
        senc_sample.iv = entry.second;
        if (subsamples) {
            uint16_t clear = static_cast<uint16_t>(
                sample_size > 8 ? 8u : sample_size / 2u);
            uint32_t protected_size = sample_size - clear;
            senc_sample.subsamples.push_back({clear, protected_size});
        }
        senc.samples.push_back(senc_sample);
        saiz.per_sample_sizes.push_back(
            static_cast<uint8_t>(sencRecordSize(senc_sample)));
    }
    traf.truns.push_back(trun);
    traf.senc = senc;
    traf.saiz = saiz;
    traf.saio = SaioSpec{};
    traf.tenc.per_sample_iv_size = iv_size;
    traf.tenc.kid = kidByte(static_cast<uint8_t>(track_id));
    return traf;
}

inline FragmentSpec makeEncryptedFragment(
    uint32_t sequence,
    uint32_t track_id,
    const std::vector<std::pair<uint32_t, std::vector<uint8_t>>>& samples,
    uint8_t iv_size = 8,
    bool subsamples = false) {
    FragmentSpec spec;
    spec.sequence = sequence;
    spec.trafs.push_back(
        makeEncryptedTraf(track_id, samples, iv_size, subsamples));
    return spec;
}

inline cmaf_test::Bytes relocateFragment(cmaf_test::BuiltFragment fragment,
                                         uint64_t new_base) {
    int64_t delta = static_cast<int64_t>(new_base) -
                    static_cast<int64_t>(fragment.layout.moof_begin);
    if (fragment.layout.saio_offset_field_abs != 0) {
        std::size_t field =
            static_cast<std::size_t>(fragment.layout.saio_offset_field_abs);
        uint32_t current = 0;
        for (std::size_t i = 0; i < 4; ++i) {
            current = (current << 8) | fragment.bytes[field + i];
        }
        uint32_t patched = static_cast<uint32_t>(
            static_cast<uint64_t>(current) + static_cast<uint64_t>(delta));
        for (int i = 3; i >= 0; --i) {
            fragment.bytes[field + static_cast<std::size_t>(i)] =
                static_cast<uint8_t>(patched & 0xFFu);
            patched >>= 8;
        }
    }
    return fragment.bytes;
}

inline cmaf_test::Bytes concatRelocated(
    std::vector<cmaf_test::BuiltFragment> fragments) {
    cmaf_test::Bytes out;
    uint64_t base = 0;
    for (cmaf_test::BuiltFragment& fragment : fragments) {
        cmaf_test::Bytes placed = relocateFragment(std::move(fragment), base);
        out.insert(out.end(), placed.begin(), placed.end());
        base += placed.size();
    }
    return out;
}

}  // namespace cmaf_test
