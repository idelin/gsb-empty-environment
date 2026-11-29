#include "mp4_builder.h"

#include <stdexcept>

namespace cmaf_test {

void putU16(Bytes& out, uint16_t value) {
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(value & 0xFF));
}

void putU24(Bytes& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>((value >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(value & 0xFF));
}

void putU32(Bytes& out, uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        out.push_back(static_cast<uint8_t>((value >> shift) & 0xFF));
    }
}

void putU64(Bytes& out, uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        out.push_back(static_cast<uint8_t>((value >> shift) & 0xFF));
    }
}

void patchU32At(Bytes& out, std::size_t offset, uint32_t value) {
    for (int i = 3; i >= 0; --i) {
        out[offset + static_cast<std::size_t>(i)] =
            static_cast<uint8_t>(value & 0xFFu);
        value >>= 8;
    }
}

uint32_t tag(char a, char b, char c, char d) {
    return (static_cast<uint32_t>(static_cast<unsigned char>(a)) << 24) |
           (static_cast<uint32_t>(static_cast<unsigned char>(b)) << 16) |
           (static_cast<uint32_t>(static_cast<unsigned char>(c)) << 8) |
           static_cast<uint32_t>(static_cast<unsigned char>(d));
}

Bytes box(uint32_t type, const Bytes& payload) {
    Bytes out;
    putU32(out, static_cast<uint32_t>(payload.size() + 8));
    putU32(out, type);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

Bytes fullBox(uint32_t type, uint8_t version, uint32_t flags, const Bytes& payload) {
    Bytes body;
    body.push_back(version);
    putU24(body, flags);
    body.insert(body.end(), payload.begin(), payload.end());
    return box(type, body);
}

Bytes makeMfhd(uint32_t sequence) {
    Bytes payload;
    putU32(payload, sequence);
    return fullBox(tag('m', 'f', 'h', 'd'), 0, 0, payload);
}

Bytes makeTfhd(const TfhdSpec& spec) {
    uint32_t flags = 0x000008;
    Bytes payload;
    putU32(payload, spec.track_id);
    if (spec.base_data_offset.has_value()) {
        flags |= 0x000001;
        putU64(payload, *spec.base_data_offset);
    }
    putU32(payload, 0);
    if (spec.default_sample_size.has_value()) {
        flags |= 0x000020;
        putU32(payload, *spec.default_sample_size);
    }
    if (spec.default_base_is_moof) {
        flags |= 0x020000;
    }
    return fullBox(tag('t', 'f', 'h', 'd'), 0, flags, payload);
}

Bytes makeTrun(const TrunSpec& spec) {
    uint32_t flags = spec.flags;
    Bytes payload;
    putU32(payload, static_cast<uint32_t>(spec.samples.size()));
    if (spec.data_offset.has_value()) {
        flags |= 0x000001;
        putU32(payload, static_cast<uint32_t>(0));
    }
    if ((flags & 0x000004) != 0) {
        putU32(payload, spec.first_sample_flags);
    }
    for (const TrunSampleSpec& sample : spec.samples) {
        if ((flags & 0x000100) != 0) {
            putU32(payload, sample.duration);
        }
        if ((flags & 0x000200) != 0) {
            putU32(payload, sample.size);
        }
        if ((flags & 0x000400) != 0) {
            putU32(payload, sample.flags);
        }
        if ((flags & 0x000800) != 0) {
            putU32(payload, static_cast<uint32_t>(sample.composition_offset));
        }
    }
    return fullBox(tag('t', 'r', 'u', 'n'), 0, flags, payload);
}

uint64_t sencRecordSize(const SencSampleSpec& sample) {
    uint64_t size = sample.iv.size();
    if (!sample.subsamples.empty()) {
        size += 2 + static_cast<uint64_t>(sample.subsamples.size()) * 6;
    }
    return size;
}

Bytes makeSenc(const SencSpec& spec, uint8_t iv_size) {
    uint32_t flags = spec.use_subsamples ? 0x02 : 0x00;
    Bytes payload;
    putU32(payload, static_cast<uint32_t>(spec.samples.size()));
    for (const SencSampleSpec& sample : spec.samples) {
        if (sample.iv.size() != iv_size) {
            throw std::runtime_error("senc IV size mismatch with tenc");
        }
        payload.insert(payload.end(), sample.iv.begin(), sample.iv.end());
        if (spec.use_subsamples) {
            putU16(payload, static_cast<uint16_t>(sample.subsamples.size()));
            for (const SubsampleSpec& sub : sample.subsamples) {
                putU16(payload, sub.clear_bytes);
                putU32(payload, sub.protected_bytes);
            }
        }
    }
    return fullBox(tag('s', 'e', 'n', 'c'), 0, flags, payload);
}

Bytes makeSaiz(const SaizSpec& spec, uint32_t sample_count, uint64_t senc_record_bytes) {
    uint32_t flags = spec.use_default_size ? 0x01 : 0x00;
    Bytes payload;
    payload.push_back(spec.default_size);
    putU32(payload, sample_count);
    if (spec.use_default_size) {
        if (senc_record_bytes !=
            static_cast<uint64_t>(spec.default_size) * sample_count) {
            throw std::runtime_error("default saiz size inconsistent with senc");
        }
    } else {
        if (spec.per_sample_sizes.size() != sample_count) {
            throw std::runtime_error("per-sample saiz entry count mismatch");
        }
        for (uint8_t entry : spec.per_sample_sizes) {
            payload.push_back(entry);
        }
    }
    return fullBox(tag('s', 'a', 'i', 'z'), 0, flags, payload);
}

Bytes makeSaio(const SaioSpec& spec, uint64_t records_begin) {
    Bytes payload;
    putU32(payload, 1);
    if (spec.version == 0) {
        putU32(payload, static_cast<uint32_t>(records_begin));
    } else {
        putU64(payload, records_begin);
    }
    return fullBox(tag('s', 'a', 'i', 'o'), spec.version, 0, payload);
}

Bytes makeTenc(const TencSpec& spec) {
    Bytes payload;
    payload.push_back(0);
    payload.push_back(spec.per_sample_iv_size);
    if (spec.kid.size() != 16) {
        throw std::runtime_error("tenc KID must be 16 bytes");
    }
    payload.insert(payload.end(), spec.kid.begin(), spec.kid.end());
    putU16(payload, 0);
    putU16(payload, 0);
    return fullBox(tag('t', 'e', 'n', 'c'), 0, 0, payload);
}

Bytes makeSchm(const std::string& scheme) {
    Bytes payload;
    putU32(payload, 0);
    putU32(payload, tag(scheme[0], scheme[1], scheme[2], scheme[3]));
    putU32(payload, 0x00010000);
    return fullBox(tag('s', 'c', 'h', 'm'), 0, 0, payload);
}

}  // namespace cmaf_test
