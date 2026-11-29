#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace cmaf_test {

using Bytes = std::vector<uint8_t>;

inline Bytes& operator+=(Bytes& lhs, const Bytes& rhs) {
    lhs.insert(lhs.end(), rhs.begin(), rhs.end());
    return lhs;
}

inline Bytes operator+(Bytes lhs, const Bytes& rhs) {
    lhs += rhs;
    return lhs;
}

void putU16(Bytes& out, uint16_t value);
void putU24(Bytes& out, uint32_t value);
void putU32(Bytes& out, uint32_t value);
void putU64(Bytes& out, uint64_t value);
void patchU32At(Bytes& out, std::size_t offset, uint32_t value);
uint32_t tag(char a, char b, char c, char d);
Bytes box(uint32_t type, const Bytes& payload);
Bytes fullBox(uint32_t type, uint8_t version, uint32_t flags, const Bytes& payload);

struct TrunSampleSpec {
    uint32_t duration = 100;
    uint32_t size = 0;
    uint32_t flags = 0;
    int32_t composition_offset = 0;
};

struct TrunSpec {
    bool present = true;
    uint32_t flags = 0;
    std::optional<int32_t> data_offset;
    uint32_t first_sample_flags = 0;
    std::vector<TrunSampleSpec> samples;
};

struct TfhdSpec {
    uint32_t track_id = 1;
    std::optional<uint64_t> base_data_offset;
    std::optional<uint32_t> default_sample_size;
    bool default_base_is_moof = false;
};

struct SubsampleSpec {
    uint16_t clear_bytes = 0;
    uint32_t protected_bytes = 0;
};

struct SencSampleSpec {
    std::vector<uint8_t> iv;
    std::vector<SubsampleSpec> subsamples;
};

struct SencSpec {
    bool present = true;
    bool use_subsamples = false;
    std::vector<SencSampleSpec> samples;
};

struct SaizSpec {
    bool present = true;
    bool use_default_size = false;
    uint8_t default_size = 0;
    std::vector<uint8_t> per_sample_sizes;
};

struct SaioSpec {
    bool present = true;
    uint8_t version = 0;
    std::optional<uint64_t> override_offset;
};

struct TencSpec {
    bool present = true;
    std::vector<uint8_t> kid;
    uint8_t per_sample_iv_size = 8;
};

struct TrafSpec {
    TfhdSpec tfhd;
    std::vector<TrunSpec> truns;
    SencSpec senc;
    SaizSpec saiz;
    SaioSpec saio;
    TencSpec tenc;
    std::string scheme = "cenc";
    bool include_schm = true;
};

struct FragmentLayout {
    uint64_t moof_begin = 0;
    uint64_t moof_end = 0;
    uint64_t mdat_begin = 0;
    uint64_t mdat_payload_begin = 0;
    uint64_t mdat_payload_end = 0;
    uint64_t senc_records_begin = 0;
    uint64_t senc_records_end = 0;
    uint64_t data_offset_field_abs = 0;
    std::vector<uint64_t> data_offset_fields;
    uint64_t saio_offset_field_abs = 0;
    uint64_t saiz_first_entry_abs = 0;
    uint64_t senc_sample_count_field_abs = 0;
};

struct BuiltFragment {
    Bytes bytes;
    FragmentLayout layout;
};

struct FragmentSpec {
    uint32_t sequence = 1;
    std::vector<TrafSpec> trafs;
    bool large_box_sizes = false;
};

BuiltFragment buildFragment(const FragmentSpec& spec);

Bytes makeMfhd(uint32_t sequence);
Bytes makeTfhd(const TfhdSpec& spec);
Bytes makeTrun(const TrunSpec& spec);
Bytes makeSenc(const SencSpec& spec, uint8_t iv_size);
Bytes makeSaiz(const SaizSpec& spec, uint32_t sample_count, uint64_t senc_record_bytes);
Bytes makeSaio(const SaioSpec& spec, uint64_t records_begin);
Bytes makeTenc(const TencSpec& spec);
Bytes makeSchm(const std::string& scheme);

uint64_t sencRecordSize(const SencSampleSpec& sample);

}  // namespace cmaf_test
