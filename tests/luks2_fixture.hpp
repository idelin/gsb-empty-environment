#pragma once

// Test-only builder for synthetic LUKS2 images.
//
// It produces the exact on-disk contract implemented by luks2guard:
//   [primary 4096B binary sector][primary JSON area (hdr_size-4096)]
//   [backup  4096B binary sector][backup  JSON area (hdr_size-4096)]
// with the modern LUKS2 binary header layout (hdr_offset @256, 64-byte csum
// @448) and checksums computed with the library's own SHA-256 routine, so
// semantic policy/overlap tests are not masked by checksum failures.

#include "luks2_guard/luks2.hpp"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <system_error>
#include <string>
#include <vector>

namespace luks2guard::testutil {

struct FixtureOptions {
    std::uint64_t hdr_size = luks2guard::kHeaderSizeMin; // 16384
    std::uint64_t seqid = 7;
    // 0 means the backup copy shares the primary seqid.
    std::uint64_t backup_seqid_override = 0;
    std::string uuid = "12345678-1234-4234-8234-123456789abc";
    // Empty means the backup shares the primary uuid.
    std::string backup_uuid_override;
    std::string label = "luks2-guard-test";

    // Keyslot 0.
    bool include_keyslot = true;
    std::string kdf_type = "argon2id";
    std::uint64_t kdf_time = 4;
    std::uint64_t kdf_memory_kib = 1048576; // 1 GiB, realistic cryptsetup default
    std::uint64_t kdf_threads = 4;
    std::string kdf_hash = "sha256";        // used by pbkdf2 variants
    std::uint64_t kdf_iterations = 200000;  // used by pbkdf2 variants
    std::string kdf_salt_hex = "00112233445566778899aabbccddeeff";
    std::string digest_hash = "sha256";      // hash used by the pbkdf2 digest entry
    std::uint64_t keyslot_key_size = 64;
    std::uint64_t keyslot_offset = 65536;        // 64 KiB
    std::uint64_t keyslot_size = 131072;         // 128 KiB

    // Segment 0 (the encrypted data segment).
    std::string encryption = "aes-xts-plain64";
    std::uint64_t segment_key_size = 64;         // 512-bit XTS key material
    std::uint64_t segment_offset = 16ULL * 1024ULL * 1024ULL; // 16 MiB
    std::uint64_t segment_size = 32ULL * 1024ULL * 1024ULL;     // 32 MiB
    bool segment_dynamic = false;
    bool include_gcm_segment = false;

    // 0 => config.json_size is set to hdr_size - 4096.
    std::uint64_t config_json_size_override = 0;

    std::uint64_t volume_size = 64ULL * 1024ULL * 1024ULL; // 64 MiB

    // Runs after both copies are fully sealed (checksums included); use for
    // post-checksum tampering such as byte flips or field patching.
    std::function<void(std::vector<std::uint8_t>&)> mutate_after_seal;
};

struct BuiltImage {
    std::vector<std::uint8_t> bytes; // exactly 2 * hdr_size metadata prefix
    std::uint64_t volume_size = 0;
    std::uint64_t hdr_size = 0;
};

inline void putLe16(std::uint8_t* p, std::uint16_t value) {
    p[0] = static_cast<std::uint8_t>(value & 0xffU);
    p[1] = static_cast<std::uint8_t>((value >> 8) & 0xffU);
}

inline void putLe64(std::uint8_t* p, std::uint64_t value) {
    for (unsigned int i = 0; i < 8U; ++i) {
        p[i] = static_cast<std::uint8_t>((value >> (8U * i)) & 0xffULL);
    }
}

inline void writeFixedString(std::uint8_t* p, std::size_t length,
                             const std::string& value) {
    const std::size_t copy_length = value.size() < length ? value.size() : length - 1U;
    if (copy_length != 0) {
        std::memcpy(p, value.data(), copy_length);
    }
    p[copy_length] = 0;
}

inline std::string buildKdfJson(const FixtureOptions& options) {
    std::string kdf = "\"kdf\": {\"type\":\"" + options.kdf_type + "\"";
    if (options.kdf_type == "argon2id") {
        kdf += ",\"time\":" + std::to_string(options.kdf_time);
        kdf += ",\"memory\":" + std::to_string(options.kdf_memory_kib);
        kdf += ",\"threads\":" + std::to_string(options.kdf_threads);
    } else {
        kdf += ",\"hash\":\"" + options.kdf_hash + "\"";
        kdf += ",\"iterations\":" + std::to_string(options.kdf_iterations);
    }
    kdf += ",\"salt\":\"" + options.kdf_salt_hex + "\"}";
    return kdf;
}

inline std::string buildJson(const FixtureOptions& options) {
    const std::uint64_t json_area_size = options.hdr_size - luks2guard::kBinarySectorSize;
    const std::uint64_t config_json_size =
        options.config_json_size_override != 0 ? options.config_json_size_override
                                               : json_area_size;

    std::string json = "{";

    json += "\"keyslots\":{";
    if (options.include_keyslot) {
        json += "\"0\":{\"type\":\"luks2\",\"key_size\":" +
                std::to_string(options.keyslot_key_size) +
                ",\"area\":{\"type\":\"linear\",\"offset\":" +
                std::to_string(options.keyslot_offset) + ",\"size\":" +
                std::to_string(options.keyslot_size) + "}," +
                buildKdfJson(options) +
                ",\"af\":{\"type\":\"luks1\",\"hash\":\"sha256\",\"stripes\":32},"
                "\"checksum\":{\"type\":\"sha256\",\"digest\":"
                "\"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f\"}}" ;
    }
    json += "},";

    json += "\"tokens\":{\"0\":{\"type\":\"luks2-keyring\",\"key_description\":\"test-key\"}},";

    json += "\"segments\":{";
    json += "\"0\":{\"type\":\"linear\",\"offset\":" +
            std::to_string(options.segment_offset) + ",\"size\":";
    if (options.segment_dynamic) {
        json += "\"dynamic\"";
    } else {
        json += std::to_string(options.segment_size);
    }
    json += ",\"iv_tweak\":0,\"encryption\":\"" + options.encryption +
            "\",\"key_size\":" + std::to_string(options.segment_key_size) +
            ",\"sector_size\":512}";
    if (options.include_gcm_segment) {
        const std::uint64_t gcm_offset =
            options.segment_offset + options.segment_size;
        json += ",\"1\":{\"type\":\"linear\",\"offset\":" +
                std::to_string(gcm_offset) + ",\"size\":8388608"
                ",\"iv_tweak\":0,\"encryption\":\"aes-gcm-random\",\"key_size\":32"
                ",\"sector_size\":4096}";
    }
    json += "},";

    json += "\"digests\":{\"0\":{\"type\":\"pbkdf2\",\"hash\":\"" +
            options.digest_hash + "\","
            "\"iterations\":100000,\"salt\":\"a1b2c3d4e5f60718293a4b5c6d7e8f90\","
            "\"digest\":\"d4e5f60718293a4b5c6d7e8f900112233445566778899aabbccddeeff001122\"}},";

    json += "\"config\":{\"json_size\":" + std::to_string(config_json_size) +
            ",\"keyslots_size\":16744448,\"flags\":[],\"requirements\":[]}}";

    return json;
}

// Writes `json` into the JSON area of one copy, space-pads the remainder, and
// recomputes the 64-byte csum field (first 32 bytes = SHA-256 digest).
inline void resealCopy(std::vector<std::uint8_t>& image, std::uint64_t base,
                       std::uint64_t hdr_size, const std::string& json) {
    const std::size_t json_length =
        static_cast<std::size_t>(hdr_size - luks2guard::kBinarySectorSize);
    std::uint8_t* sector = image.data() + static_cast<std::size_t>(base);
    std::uint8_t* json_area = sector + luks2guard::kBinarySectorSize;

    const std::size_t written = json.size() < json_length ? json.size() : json_length;
    std::memcpy(json_area, json.data(), written);
    if (written < json_length) {
        // LUKS2 spec: JSON is a NUL-terminated C string and the unused
        // remainder of the fixed JSON area is zero-filled.
        std::memset(json_area + written, 0, json_length - written);
    }

    const auto digest = luks2guard::computeHeaderChecksum(sector, json_area, json_length);
    std::memcpy(sector + luks2guard::kOffsetChecksum, digest.data(), digest.size());
}

inline BuiltImage buildImage(const FixtureOptions& options) {
    BuiltImage image;
    image.hdr_size = options.hdr_size;
    image.volume_size = options.volume_size;
    image.bytes.assign(static_cast<std::size_t>(2U * options.hdr_size), 0);

    const std::string json = buildJson(options);

    for (unsigned int copy = 0; copy < 2U; ++copy) {
        const std::uint64_t base = copy == 0U ? 0 : options.hdr_size;
        std::uint8_t* sector = image.bytes.data() + static_cast<std::size_t>(base);
        const auto& magic =
            copy == 0U ? luks2guard::kMagicPrimary : luks2guard::kMagicBackup;

        std::memcpy(sector + luks2guard::kOffsetMagic, magic.data(),
                    luks2guard::kMagicLength);
        putLe16(sector + luks2guard::kOffsetVersion, luks2guard::kLuks2Version);
        putLe64(sector + luks2guard::kOffsetHdrSize, options.hdr_size);

        const std::uint64_t seqid =
            (copy == 1U && options.backup_seqid_override != 0)
                ? options.backup_seqid_override
                : options.seqid;
        putLe64(sector + luks2guard::kOffsetSeqid, seqid);

        writeFixedString(sector + luks2guard::kOffsetLabel,
                         luks2guard::kLabelLength, options.label);
        writeFixedString(sector + luks2guard::kOffsetChecksumAlg,
                         luks2guard::kChecksumAlgLength, "sha256");

        for (std::size_t i = 0; i < luks2guard::kSaltLength; ++i) {
            sector[luks2guard::kOffsetSalt + i] =
                static_cast<std::uint8_t>((i * 7U + copy * 31U) & 0xffU);
        }

        const std::string& uuid =
            (copy == 1U && !options.backup_uuid_override.empty())
                ? options.backup_uuid_override
                : options.uuid;
        writeFixedString(sector + luks2guard::kOffsetUuid,
                         luks2guard::kUuidLength, uuid);

        // subsystem field stays zeroed; reserved padding stays zeroed.
        putLe64(sector + luks2guard::kOffsetHdrOffset, base);

        resealCopy(image.bytes, base, options.hdr_size, json);
    }

    if (options.mutate_after_seal) {
        options.mutate_after_seal(image.bytes);
    }
    return image;
}

// Writes the metadata prefix and extends the file to the declared volume size
// (sparse on most filesystems), so file-size based verification sees a real
// volume of the expected total size.
inline void writeFixtureFile(const BuiltImage& image, const std::string& path) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        throw std::runtime_error("cannot create fixture file: " + path);
    }
    output.write(reinterpret_cast<const char*>(image.bytes.data()),
                 static_cast<std::streamsize>(image.bytes.size()));
    output.close();
    std::error_code ec;
    std::filesystem::resize_file(path, image.volume_size, ec);
    if (ec) {
        throw std::runtime_error("cannot resize fixture file '" + path + "': " +
                                 ec.message());
    }
}

} // namespace luks2guard::testutil
