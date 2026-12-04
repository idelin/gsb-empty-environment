#ifndef BITLOCKER_TEST_FIXTURE_HPP
#define BITLOCKER_TEST_FIXTURE_HPP

#include <bitlocker/bitlocker.hpp>

#include "test_crypto.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace testfixture {

using Bytes = std::vector<std::uint8_t>;

constexpr std::size_t kCopyOffset0 = 4096;
constexpr std::size_t kCopyOffset1 = 8192;
constexpr std::size_t kCopyOffset2 = 12288;

inline void putLe16(Bytes& out, std::size_t offset, std::uint16_t value) {
    out[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    out[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
}

inline void putLe32(Bytes& out, std::size_t offset, std::uint32_t value) {
    for (std::size_t i = 0; i < 4; ++i) {
        out[offset + i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU);
    }
}

inline void putLe64(Bytes& out, std::size_t offset, std::uint64_t value) {
    for (std::size_t i = 0; i < 8; ++i) {
        out[offset + i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU);
    }
}

inline Bytes makeDatum(std::uint16_t entry_type,
                      std::uint16_t value_type,
                      const Bytes& value,
                      std::uint16_t error_status = 0) {
    Bytes datum;
    datum.reserve(bitlocker::kDatumHeaderSize + value.size());
    const std::uint16_t datum_size =
        static_cast<std::uint16_t>(bitlocker::kDatumHeaderSize + value.size());
    datum.resize(bitlocker::kDatumHeaderSize);
    putLe16(datum, 0, datum_size);
    putLe16(datum, 2, entry_type);
    putLe16(datum, 4, value_type);
    putLe16(datum, 6, error_status);
    datum.insert(datum.end(), value.begin(), value.end());
    return datum;
}

inline Bytes stretchDatum(const std::array<std::uint8_t, 16>& salt,
                          std::uint32_t iterations) {
    Bytes value;
    value.reserve(20);
    value.insert(value.end(), salt.begin(), salt.end());
    value.resize(value.size() + 4);
    putLe32(value, 16, iterations);
    return makeDatum(static_cast<std::uint16_t>(bitlocker::EntryType::Vmk),
                     static_cast<std::uint16_t>(bitlocker::ValueType::StretchKey),
                     value);
}

inline Bytes ccmDatum(std::uint16_t entry_type,
                     const Bytes& key,
                     const std::array<std::uint8_t, bitlocker::kNonceSize>& nonce,
                     const Bytes& plaintext,
                     bool tamper_tag = false) {
    std::array<std::uint8_t, bitlocker::kMacSize> tag{};
    Bytes ciphertext = testcrypto::ccmSeal(key, nonce, plaintext, tag);
    Bytes value;
    value.reserve(nonce.size() + ciphertext.size() + tag.size());
    value.insert(value.end(), nonce.begin(), nonce.end());
    value.insert(value.end(), ciphertext.begin(), ciphertext.end());
    value.insert(value.end(), tag.begin(), tag.end());
    Bytes datum = makeDatum(
        entry_type,
        static_cast<std::uint16_t>(bitlocker::ValueType::AesCcmEnc),
        value);
    if (tamper_tag && !datum.empty()) {
        datum.back() = static_cast<std::uint8_t>(datum.back() ^ 0xFFU);
    }
    return datum;
}

struct ReplicaSpec {
    std::uint32_t generation = 3;
    std::uint32_t version = 2;
    std::uint32_t algorithm =
        static_cast<std::uint32_t>(bitlocker::FvekAlgorithm::Aes256Ccm);
    std::array<std::uint8_t, bitlocker::kProtectionIdSize> protection_id = {
        0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
        0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F};
    std::array<std::uint8_t, 16> salt = {
        0x50, 0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57,
        0x58, 0x59, 0x5A, 0x5B, 0x5C, 0x5D, 0x5E, 0x5F};
    std::uint32_t stretch_iterations = 32;
    Bytes secret = bitlocker::encodeUtf16Le("bitlocker-test-password");
    Bytes vmk = Bytes(32);
    Bytes fvek = Bytes(32);
    std::array<std::uint8_t, bitlocker::kNonceSize> vmk_nonce = {
        0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x77,
        0x78, 0x79, 0x7A, 0x7B};
    std::array<std::uint8_t, bitlocker::kNonceSize> fvek_nonce = {
        0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
        0x88, 0x89, 0x8A, 0x8B};
    bool raw_fvek = false;
    bool tamper_vmk_tag = false;
};

inline ReplicaSpec defaultSpec() {
    ReplicaSpec spec;
    for (std::size_t i = 0; i < spec.vmk.size(); ++i) {
        spec.vmk[i] = static_cast<std::uint8_t>(0x20 + i);
        spec.fvek[i] = static_cast<std::uint8_t>(0x40 + i);
    }
    return spec;
}

inline Bytes buildReplica(const ReplicaSpec& spec) {
    std::array<std::uint8_t, bitlocker::kSha256Size> kek{};
    const bitlocker::Sha256Callback sha = testcrypto::sha256Callback();
    const bitlocker::Status kek_status = bitlocker::deriveStretchKek(
        bitlocker::ByteView(spec.secret.data(), spec.secret.size()),
        bitlocker::ByteView(spec.salt.data(), spec.salt.size()),
        spec.stretch_iterations,
        1,
        sha,
        kek);
    if (kek_status != bitlocker::Status::Ok) {
        return {};
    }

    Bytes protector_children;
    const Bytes stretch = stretchDatum(spec.salt, spec.stretch_iterations);
    protector_children.insert(protector_children.end(), stretch.begin(), stretch.end());
    const Bytes vmk_envelope = ccmDatum(
        static_cast<std::uint16_t>(bitlocker::EntryType::Vmk),
        Bytes(kek.begin(), kek.end()),
        spec.vmk_nonce,
        spec.vmk,
        spec.tamper_vmk_tag);
    protector_children.insert(protector_children.end(),
                              vmk_envelope.begin(), vmk_envelope.end());

    Bytes vmk_value;
    vmk_value.insert(vmk_value.end(), spec.protection_id.begin(),
                     spec.protection_id.end());
    vmk_value.insert(vmk_value.end(), protector_children.begin(),
                     protector_children.end());
    const Bytes vmk_datum = makeDatum(
        static_cast<std::uint16_t>(bitlocker::EntryType::Vmk),
        static_cast<std::uint16_t>(bitlocker::ValueType::Vmk),
        vmk_value);

    Bytes entries = vmk_datum;
    if (spec.raw_fvek) {
        const Bytes raw_fvek_datum = makeDatum(
            static_cast<std::uint16_t>(bitlocker::EntryType::Fvek),
            static_cast<std::uint16_t>(bitlocker::ValueType::Key),
            spec.fvek);
        entries.insert(entries.end(), raw_fvek_datum.begin(),
                       raw_fvek_datum.end());
    } else {
        const Bytes fvek_datum = ccmDatum(
            static_cast<std::uint16_t>(bitlocker::EntryType::Fvek),
            spec.vmk,
            spec.fvek_nonce,
            spec.fvek);
        entries.insert(entries.end(), fvek_datum.begin(), fvek_datum.end());
    }

    const std::uint32_t validation_size =
        static_cast<std::uint32_t>(bitlocker::kDatumHeaderSize +
                                   bitlocker::kValidationDigestSize);
    const std::uint32_t total_size =
        bitlocker::kMetadataHeaderSize + static_cast<std::uint32_t>(entries.size()) +
        validation_size;

    Bytes header(bitlocker::kMetadataHeaderSize, 0);
    putLe32(header, 0, total_size);
    putLe32(header, 4, spec.version);
    putLe32(header, 8, bitlocker::kMetadataHeaderSize);
    putLe32(header, 12, total_size);
    putLe32(header, 16, spec.algorithm);
    putLe32(header, 20, spec.generation);
    putLe32(header, 24, 0);

    Bytes prefix = header;
    prefix.insert(prefix.end(), entries.begin(), entries.end());
    std::array<std::uint8_t, bitlocker::kSha256Size> digest{};
    testcrypto::sha256(prefix.data(), prefix.size(), digest.data());
    const Bytes validation = makeDatum(
        static_cast<std::uint16_t>(bitlocker::EntryType::TailValidation),
        static_cast<std::uint16_t>(bitlocker::ValueType::Key),
        Bytes(digest.begin(), digest.end()));

    Bytes replica = prefix;
    replica.insert(replica.end(), validation.begin(), validation.end());
    return replica;
}

inline Bytes buildImage(const std::array<Bytes, 3>& replicas,
                       const std::array<std::uint64_t, 3>& offsets = {
                           kCopyOffset0, kCopyOffset1, kCopyOffset2}) {
    Bytes media(16384, 0);
    Bytes info(bitlocker::kFveInfoHeaderSize, 0);
    std::copy(bitlocker::kFveSignature.begin(), bitlocker::kFveSignature.end(),
              info.begin());
    const std::array<std::uint8_t, bitlocker::kGuidSize> guid = {
        0x9A, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x11,
        0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99};
    std::copy(guid.begin(), guid.end(), info.begin() + 8);
    putLe32(info, 24, 1);
    for (std::size_t i = 0; i < 3; ++i) {
        putLe64(info, 32 + i * 8, offsets[i]);
    }
    std::copy(info.begin(), info.end(), media.begin());

    for (std::size_t i = 0; i < 3; ++i) {
        const std::size_t offset = static_cast<std::size_t>(offsets[i]);
        if (offset + replicas[i].size() > media.size()) {
            return {};
        }
        std::copy(replicas[i].begin(), replicas[i].end(), media.begin() + offset);
    }
    return media;
}

inline Bytes buildStandardImage(const ReplicaSpec& spec = defaultSpec()) {
    const Bytes replica = buildReplica(spec);
    const std::array<Bytes, 3> replicas = {replica, replica, replica};
    return buildImage(replicas);
}

inline Bytes buildNestedChain(std::size_t depth) {
    Bytes leaf = makeDatum(
        static_cast<std::uint16_t>(bitlocker::EntryType::Vmk),
        static_cast<std::uint16_t>(bitlocker::ValueType::Key),
        Bytes{0x01, 0x02, 0x03});
    for (std::size_t i = 0; i < depth; ++i) {
        leaf = makeDatum(
            static_cast<std::uint16_t>(bitlocker::EntryType::Vmk),
            static_cast<std::uint16_t>(bitlocker::ValueType::Vmk),
            leaf);
    }
    return leaf;
}

}  // namespace testfixture

#endif
