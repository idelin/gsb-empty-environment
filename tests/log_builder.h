#ifndef TPMATTEST_TESTS_LOG_BUILDER_H
#define TPMATTEST_TESTS_LOG_BUILDER_H

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "tpmattest/event_log.h"
#include "tpmattest/sha256.h"
#include "tpmattest/sha384.h"

namespace tpmattest_test {

using Bytes = std::vector<std::uint8_t>;

inline void appendU8(Bytes& out, std::uint8_t value) {
    out.push_back(value);
}

inline void appendU16(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
}

inline void appendU32(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFU));
}

inline void appendBytes(Bytes& out, const Bytes& data) {
    out.insert(out.end(), data.begin(), data.end());
}

inline void appendBytes(Bytes& out, const std::uint8_t* data, std::size_t length) {
    out.insert(out.end(), data, data + length);
}

inline Bytes asBytes(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

inline std::uint16_t digestLength(std::uint16_t algorithm) {
    if (algorithm == tpmattest::kTpmAlgSha256) {
        return static_cast<std::uint16_t>(tpmattest::Sha256::kDigestSize);
    }
    return static_cast<std::uint16_t>(tpmattest::Sha384::kDigestSize);
}

inline Bytes hashFor(std::uint16_t algorithm, const Bytes& data) {
    if (algorithm == tpmattest::kTpmAlgSha256) {
        auto digest = tpmattest::Sha256::hash(data);
        return Bytes(digest.begin(), digest.end());
    }
    auto digest = tpmattest::Sha384::hash(data);
    return Bytes(digest.begin(), digest.end());
}

// Builds the leading legacy TCG_PCR_EVENT carrying TCG_EfiSpecIDEventStruct.
// Optional knobs let tests corrupt individual fields.
struct SpecIdOptions {
    std::uint32_t pcr_index = 0;
    std::uint32_t event_type = tpmattest::kEvNoAction;
    bool zero_legacy_digest = true;
    const char* signature = "Spec ID Event03";
    std::uint32_t platform_class = 0;
    std::uint8_t spec_minor = 2;
    std::uint8_t spec_major = 2;
    std::uint8_t spec_errata = 0;
    std::uint8_t uintn_size = 2;
    std::vector<std::uint16_t> algorithms{
        tpmattest::kTpmAlgSha256, tpmattest::kTpmAlgSha384};
    Bytes vendor_info{0x00};
};

inline Bytes buildSpecIdEvent(const SpecIdOptions& options = SpecIdOptions{}) {
    Bytes event_data;
    // 16-byte signature field, NUL-padded.
    Bytes signature(16U, 0U);
    const std::string signature_text(options.signature);
    for (std::size_t i = 0; i < signature_text.size() && i < 16U; ++i) {
        signature[i] = static_cast<std::uint8_t>(signature_text[i]);
    }
    appendBytes(event_data, signature);
    appendU32(event_data, options.platform_class);
    appendU8(event_data, options.spec_minor);
    appendU8(event_data, options.spec_major);
    appendU8(event_data, options.spec_errata);
    appendU8(event_data, options.uintn_size);
    appendU32(event_data, static_cast<std::uint32_t>(options.algorithms.size()));
    for (std::uint16_t algorithm : options.algorithms) {
        appendU16(event_data, algorithm);
        appendU16(event_data, digestLength(algorithm));
    }
    appendBytes(event_data, options.vendor_info);

    Bytes out;
    appendU32(out, options.pcr_index);
    appendU32(out, options.event_type);
    Bytes legacy_digest(20U, 0U);
    if (!options.zero_legacy_digest) {
        legacy_digest[0] = 0xABU;
    }
    appendBytes(out, legacy_digest);
    appendU32(out, static_cast<std::uint32_t>(event_data.size()));
    appendBytes(out, event_data);
    return out;
}

struct Event2Options {
    std::uint32_t pcr_index = 0;
    std::uint32_t event_type = tpmattest::kEvEfiVariableDriverConfig;
    // When empty, digests are computed from event_data per active bank.
    std::map<std::uint16_t, Bytes> digest_overrides;
    Bytes event_data;
};

inline Bytes buildEvent2(const std::vector<std::uint16_t>& algorithms,
                         const Event2Options& options) {
    Bytes out;
    appendU32(out, options.pcr_index);
    appendU32(out, options.event_type);
    appendU32(out, static_cast<std::uint32_t>(algorithms.size()));
    for (std::uint16_t algorithm : algorithms) {
        appendU16(out, algorithm);
        appendU16(out, digestLength(algorithm));
        const auto override_it = options.digest_overrides.find(algorithm);
        Bytes digest = (override_it != options.digest_overrides.end())
                           ? override_it->second
                           : hashFor(algorithm, options.event_data);
        appendBytes(out, digest);
    }
    appendU32(out, static_cast<std::uint32_t>(options.event_data.size()));
    appendBytes(out, options.event_data);
    return out;
}

inline Bytes startupLocalityEvent(std::uint8_t locality) {
    Bytes event_data(16U, 0U);
    const std::string signature = "StartupLocality";
    for (std::size_t i = 0; i < signature.size(); ++i) {
        event_data[i] = static_cast<std::uint8_t>(signature[i]);
    }
    event_data.push_back(locality);

    Event2Options options;
    options.pcr_index = 0;
    options.event_type = tpmattest::kEvNoAction;
    options.event_data = event_data;
    // EV_NO_ACTION digest values are not consumed by replay; emit zeros.
    for (std::uint16_t algorithm :
         {tpmattest::kTpmAlgSha256, tpmattest::kTpmAlgSha384}) {
        options.digest_overrides[algorithm] =
            Bytes(static_cast<std::size_t>(digestLength(algorithm)), 0U);
    }
    return buildEvent2({tpmattest::kTpmAlgSha256, tpmattest::kTpmAlgSha384},
                       options);
}

inline Bytes separatorEvent(
    std::uint32_t pcr_index, std::uint32_t value,
    const std::vector<std::uint16_t>& algorithms =
        std::vector<std::uint16_t>{tpmattest::kTpmAlgSha256,
                                   tpmattest::kTpmAlgSha384}) {
    Bytes event_data;
    appendU32(event_data, value);
    Event2Options options;
    options.pcr_index = pcr_index;
    options.event_type = tpmattest::kEvSeparator;
    options.event_data = event_data;
    return buildEvent2(algorithms, options);
}

// Independent replayer used to cross-check the library from the tests.
inline Bytes independentExtend(std::uint16_t algorithm, const Bytes& pcr,
                               const Bytes& digest) {
    Bytes combined = pcr;
    combined.insert(combined.end(), digest.begin(), digest.end());
    return hashFor(algorithm, combined);
}

}  // namespace tpmattest_test

#endif  // TPMATTEST_TESTS_LOG_BUILDER_H
