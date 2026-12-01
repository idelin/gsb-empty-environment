#include "luks2_guard/luks2.hpp"

#include "luks2_guard/json.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace luks2guard {

const std::array<std::uint8_t, kMagicLength> kMagicPrimary = {
    0x4cU, 0x55U, 0x4bU, 0x53U, 0xbaU, 0xbeU}; // "LUKS\xba\xbe"
const std::array<std::uint8_t, kMagicLength> kMagicBackup = {
    0x53U, 0x4bU, 0x55U, 0x4cU, 0xbaU, 0xbeU}; // "SKUL\xba\xbe"

namespace {

std::uint16_t loadLe16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(p[0]) |
        (static_cast<std::uint16_t>(p[1]) << 8));
}

std::uint64_t loadLe64(const std::uint8_t* p) {
    std::uint64_t value = 0;
    for (unsigned int i = 0; i < 8U; ++i) {
        value |= static_cast<std::uint64_t>(p[i]) << (8U * i);
    }
    return value;
}

std::string fixedField(const std::uint8_t* p, std::size_t length) {
    std::size_t actual = 0;
    while (actual < length && p[actual] != 0) {
        ++actual;
    }
    return std::string(reinterpret_cast<const char*>(p), actual);
}

bool isPrintableAscii(const std::string& text) {
    for (char ch : text) {
        const auto byte = static_cast<unsigned char>(ch);
        if (byte < 0x20U || byte > 0x7eU) {
            return false;
        }
    }
    return true;
}

bool isHexDigit(unsigned char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
           (ch >= 'A' && ch <= 'F');
}

// Canonical 8-4-4-4-12 UUID, as stored in the 40-byte uuid field.
bool isCanonicalUuid(const std::string& text) {
    if (text.size() != 36U) {
        return false;
    }
    const std::size_t dashes[] = {8U, 13U, 18U, 23U};
    for (std::size_t dash : dashes) {
        if (text[dash] != '-') {
            return false;
        }
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (i == 8U || i == 13U || i == 18U || i == 23U) {
            continue;
        }
        if (!isHexDigit(static_cast<unsigned char>(text[i]))) {
            return false;
        }
    }
    return true;
}

bool isPowerOfTwo(std::uint64_t value) {
    return value != 0 && (value & (value - 1U)) == 0;
}

// Computes offset + size with unsigned 64-bit overflow protection.
bool checkedEnd(std::uint64_t offset, std::uint64_t size, std::uint64_t& end) {
    if (size > std::numeric_limits<std::uint64_t>::max() - offset) {
        return false;
    }
    end = offset + size;
    return true;
}

std::string magicHex(const std::array<std::uint8_t, kMagicLength>& magic) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    for (std::uint8_t byte : magic) {
        out.push_back(digits[byte >> 4]);
        out.push_back(digits[byte & 0x0fU]);
    }
    return out;
}

std::string trimTrailingWhitespace(const std::string& text) {
    std::size_t end = text.size();
    while (end > 0) {
        const char ch = text[end - 1U];
        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
            --end;
        } else {
            break;
        }
    }
    return text.substr(0, end);
}

// The JSON metadata area stores the JSON document as a NUL-terminated C
// string; the unused tail is zero-filled per the LUKS2 specification. Returns
// the document prefix (or the whole area when it contains no NUL).
std::string jsonDocumentPrefix(const std::string& area) {
    const std::size_t nul = area.find('\0');
    if (nul == std::string::npos) {
        return area;
    }
    return area.substr(0, nul);
}

bool jsonAreaTailZeroed(const std::string& area) {
    const std::size_t nul = area.find('\0');
    if (nul == std::string::npos) {
        return true;
    }
    for (std::size_t i = nul + 1U; i < area.size(); ++i) {
        if (area[i] != 0) {
            return false;
        }
    }
    return true;
}

VerifyResult makeErrorResult(std::string message) {
    VerifyResult result;
    result.valid = false;
    result.errors.push_back(std::move(message));
    return result;
}

// Reads a required unsigned 64-bit field from a JSON object. Honors the
// policy toggle for decimal-string encoded integers.
std::uint64_t readU64Field(const json::Value& object, const char* key,
                          const Policy& policy, const std::string& context,
                          std::vector<std::string>& errors, bool& ok) {
    ok = false;
    const json::Value* value = object.find(key);
    if (value == nullptr) {
        errors.push_back(context + ": missing required field '" + key + "'");
        return 0;
    }
    if (value->type == json::Type::String && !policy.accept_string_integers) {
        errors.push_back(context + ": field '" + key + "' must be a JSON integer");
        return 0;
    }
    try {
        const std::uint64_t parsed = json::readU64(*value, context + "." + key);
        ok = true;
        return parsed;
    } catch (const json::JsonError& e) {
        errors.push_back(e.what());
        return 0;
    }
}

std::string readStringField(const json::Value& object, const char* key,
                            const std::string& context,
                            std::vector<std::string>& errors, bool& ok) {
    ok = false;
    const json::Value* value = object.find(key);
    if (value == nullptr) {
        errors.push_back(context + ": missing required field '" + key + "'");
        return {};
    }
    if (value->type != json::Type::String) {
        errors.push_back(context + ": field '" + key + "' must be a JSON string");
        return {};
    }
    ok = true;
    return value->string;
}

void parseBinarySector(const std::uint8_t* sector, std::size_t available,
                       std::uint64_t base_offset, bool is_backup,
                       HeaderInfo& info,
                       std::vector<std::string>& errors,
                       std::vector<std::string>& warnings) {
    info.base_offset = base_offset;
    info.is_backup = is_backup;
    const std::string who = is_backup ? "backup" : "primary";

    if (available < kBinarySectorSize) {
        errors.push_back(who + " LUKS2 binary header truncated: need 4096 bytes, have " +
                         std::to_string(available));
        return;
    }

    const auto& expected_magic = is_backup ? kMagicBackup : kMagicPrimary;
    info.magic_ok =
        std::memcmp(sector + kOffsetMagic, expected_magic.data(), kMagicLength) == 0;
    if (!info.magic_ok) {
        errors.push_back(who + " LUKS2 header magic mismatch at offset 0: expected " +
                         magicHex(expected_magic) + " (" + (is_backup ? "SKUL" : "LUKS") +
                         "\\xba\\xbe), got " +
                         magicHex(std::array<std::uint8_t, kMagicLength>{
                             sector[0], sector[1], sector[2], sector[3], sector[4], sector[5]}));
    }

    info.version = loadLe16(sector + kOffsetVersion);
    info.version_ok = info.version == kLuks2Version;
    if (!info.version_ok) {
        errors.push_back(who + " LUKS2 version mismatch: found " +
                         std::to_string(info.version) + ", required 2");
    }

    info.hdr_size = loadLe64(sector + kOffsetHdrSize);
    info.hdr_size_valid = info.hdr_size >= kHeaderSizeMin &&
                          info.hdr_size <= kHeaderSizeMax &&
                          isPowerOfTwo(info.hdr_size);
    if (!info.hdr_size_valid) {
        errors.push_back(who + " hdr_size " + std::to_string(info.hdr_size) +
                         " is invalid: must be a power of two in [16384, 4194304] bytes");
    }

    info.seqid = loadLe64(sector + kOffsetSeqid);

    info.label = fixedField(sector + kOffsetLabel, kLabelLength);
    if (!info.label.empty() && !isPrintableAscii(info.label)) {
        warnings.push_back(who + " header label contains non-printable ASCII bytes");
    }

    info.checksum_alg = fixedField(sector + kOffsetChecksumAlg, kChecksumAlgLength);
    if (info.checksum_alg != "sha256") {
        errors.push_back(who + " header checksum algorithm '" + info.checksum_alg +
                         "' is not supported by this verifier (only 'sha256' is built in)");
    }

    std::memcpy(info.salt.data(), sector + kOffsetSalt, kSaltLength);

    info.uuid = fixedField(sector + kOffsetUuid, kUuidLength);
    if (!isCanonicalUuid(info.uuid)) {
        errors.push_back(who + " header uuid '" + info.uuid +
                         "' is not a canonical 8-4-4-4-12 UUID");
    }

    info.subsystem = fixedField(sector + kOffsetSubsystem, kSubsystemLength);

    info.hdr_offset = loadLe64(sector + kOffsetHdrOffset);
    info.hdr_offset_ok = info.hdr_offset == base_offset;
    if (!info.hdr_offset_ok) {
        errors.push_back(who + " hdr_offset self-reference error: field declares " +
                         std::to_string(info.hdr_offset) +
                         " but this copy is physically located at offset " +
                         std::to_string(base_offset));
    }

    std::memcpy(info.checksum.data(), sector + kOffsetChecksum, kChecksumLength);

    bool reserved_zero = true;
    for (std::size_t i = 0; i < kReservedPaddingLength; ++i) {
        if (sector[kOffsetReservedPadding + i] != 0) {
            reserved_zero = false;
        }
    }
    for (std::size_t i = 0; i < kBinarySectorSize - kOffsetSectorPadding; ++i) {
        if (sector[kOffsetSectorPadding + i] != 0) {
            reserved_zero = false;
        }
    }
    if (!reserved_zero) {
        warnings.push_back(who + " header reserved padding region is not zeroed");
    }
}

void verifyCopyChecksum(const std::uint8_t* data, std::size_t length,
                        std::uint64_t base_offset, HeaderInfo& info,
                        std::vector<std::string>& errors) {
    const std::size_t json_length =
        static_cast<std::size_t>(info.hdr_size - kBinarySectorSize);
    const std::size_t required =
        static_cast<std::size_t>(base_offset) + kBinarySectorSize + json_length;
    if (length < required) {
        errors.push_back(std::string(info.is_backup ? "backup" : "primary") +
                         " checksum area truncated: need " + std::to_string(required) +
                         " bytes, have " + std::to_string(length));
        return;
    }

    const std::uint8_t* sector = data + static_cast<std::size_t>(base_offset);
    const std::uint8_t* json_area = sector + kBinarySectorSize;

    info.checksum_digest = computeHeaderChecksum(sector, json_area, json_length);
    info.checksum_computed = true;

    std::uint8_t expected[kChecksumLength] = {};
    std::memcpy(expected, info.checksum_digest.data(), 32);
    info.checksum_valid =
        constantTimeEqual(expected, info.checksum.data(), kChecksumLength);

    if (!info.checksum_valid) {
        errors.push_back(std::string(info.is_backup ? "backup" : "primary") +
                         " LUKS2 header SHA-256 checksum mismatch: the 64-byte csum "
                         "field does not match the independently recomputed SHA-256 over "
                         "the zeroed 4096-byte binary sector plus the JSON area");
    }
}

void validateKdf(const json::Value& kdf, const Policy& policy,
                 const std::string& context, KeyslotInfo& slot,
                 std::vector<std::string>& errors) {
    bool type_ok = false;
    const std::string kdf_type =
        readStringField(kdf, "type", context + ".kdf", errors, type_ok);
    if (!type_ok) {
        return;
    }
    slot.kdf_type = kdf_type;

    if (kdf_type == "argon2id") {
        bool time_ok = false;
        const std::uint64_t time_cost =
            readU64Field(kdf, "time", policy, context + ".kdf", errors, time_ok);
        if (time_ok) {
            slot.kdf_time = time_cost;
            if (time_cost < policy.argon2id_min_time) {
                errors.push_back(context + ".kdf: argon2id time cost " +
                                 std::to_string(time_cost) + " is below the minimum safe "
                                 "baseline " + std::to_string(policy.argon2id_min_time) +
                                 " (offline brute-force resistance)");
            }
        }

        bool memory_ok = false;
        const std::uint64_t memory_kib =
            readU64Field(kdf, "memory", policy, context + ".kdf", errors, memory_ok);
        if (memory_ok) {
            slot.kdf_memory_kib = memory_kib;
            if (memory_kib < policy.argon2id_min_memory_kib) {
                errors.push_back(context + ".kdf: argon2id memory cost " +
                                 std::to_string(memory_kib) +
                                 " KiB is below the minimum safe baseline " +
                                 std::to_string(policy.argon2id_min_memory_kib) +
                                 " KiB (" +
                                 std::to_string(policy.argon2id_min_memory_kib / 1024U) +
                                 " MiB)");
            }
        }

        bool threads_ok = false;
        const std::uint64_t threads =
            readU64Field(kdf, "threads", policy, context + ".kdf", errors, threads_ok);
        if (threads_ok) {
            slot.kdf_threads = threads;
            if (threads == 0) {
                errors.push_back(context + ".kdf: argon2id threads must be at least 1");
            }
        }

        const json::Value* salt = kdf.find("salt");
        if (salt == nullptr || salt->type != json::Type::String || salt->string.empty()) {
            errors.push_back(context + ".kdf: argon2id requires a non-empty 'salt' string");
        }
        return;
    }

    // Any non-argon2id KDF is a downgrade/unsupported configuration. In
    // particular pbkdf2 with sha1 is the classic weak-downgrade target.
    bool hash_ok = false;
    slot.kdf_hash = readStringField(kdf, "hash", context + ".kdf", errors, hash_ok);
    bool iterations_ok = false;
    slot.kdf_iterations =
        readU64Field(kdf, "iterations", policy, context + ".kdf", errors, iterations_ok);
    (void)iterations_ok;

    if (kdf_type == "pbkdf2") {
        const bool sha1 = slot.kdf_hash == "sha1";
        errors.push_back(context + ".kdf: forbidden password KDF downgrade to pbkdf2" +
                         (slot.kdf_hash.empty() ? "" : ("-" + slot.kdf_hash)) +
                         (sha1 ? " (weak SHA-1)" : "") +
                         "; KDF policy allows only 'argon2id' with time >= " +
                         std::to_string(policy.argon2id_min_time) + " and memory >= " +
                         std::to_string(policy.argon2id_min_memory_kib) + " KiB");
    } else {
        errors.push_back(context + ".kdf: KDF type '" + kdf_type +
                         "' is not allowed; only 'argon2id' meets the security policy");
    }
}

void validateKeyslots(const json::Value& section, const Policy& policy,
                      VerifyResult& result, std::vector<std::string>& errors) {
    for (const auto& entry : section.object) {
        const std::string& id = entry.first;
        const json::Value& slot_json = entry.second;
        const std::string context = "keyslots." + id;

        KeyslotInfo slot;
        slot.id = id;

        if (slot_json.type != json::Type::Object) {
            errors.push_back(context + ": keyslot entry must be a JSON object");
            result.keyslots.push_back(std::move(slot));
            continue;
        }

        bool type_ok = false;
        slot.type = readStringField(slot_json, "type", context, errors, type_ok);
        if (type_ok && slot.type != "luks2") {
            errors.push_back(context + ": unsupported keyslot type '" + slot.type +
                             "' (expected 'luks2')");
        }

        bool key_size_ok = false;
        slot.key_size =
            readU64Field(slot_json, "key_size", policy, context, errors, key_size_ok);
        (void)key_size_ok;

        const json::Value* area = slot_json.find("area");
        if (area == nullptr || area->type != json::Type::Object) {
            errors.push_back(context + ": missing object 'area'");
        } else {
            bool area_type_ok = false;
            const std::string area_type =
                readStringField(*area, "type", context + ".area", errors, area_type_ok);
            if (area_type_ok && area_type != "linear") {
                errors.push_back(context + ".area: only 'linear' areas are supported, got '" +
                                 area_type + "'");
            }

            bool offset_ok = false;
            bool size_ok = false;
            slot.offset =
                readU64Field(*area, "offset", policy, context + ".area", errors, offset_ok);
            slot.size =
                readU64Field(*area, "size", policy, context + ".area", errors, size_ok);
            if (offset_ok && size_ok) {
                std::uint64_t end = 0;
                if (checkedEnd(slot.offset, slot.size, end)) {
                    slot.end = end;
                    slot.interval_valid = true;
                    result.regions.push_back(
                        RegionInfo{"keyslot:" + id + ".area", slot.offset, end});
                } else {
                    errors.push_back(context + ".area: offset " +
                                     std::to_string(slot.offset) + " + size " +
                                     std::to_string(slot.size) +
                                     " overflows uint64 address space");
                }
            }
        }

        const json::Value* kdf = slot_json.find("kdf");
        if (kdf == nullptr || kdf->type != json::Type::Object) {
            errors.push_back(context + ": missing object 'kdf'");
        } else {
            validateKdf(*kdf, policy, context, slot, errors);
        }

        result.keyslots.push_back(std::move(slot));
    }
}

void validateSegments(const json::Value& section, const Policy& policy,
                      std::uint64_t volume_size, VerifyResult& result,
                      std::vector<std::string>& errors) {
    for (const auto& entry : section.object) {
        const std::string& id = entry.first;
        const json::Value& segment_json = entry.second;
        const std::string context = "segments." + id;

        SegmentInfo segment;
        segment.id = id;

        if (segment_json.type != json::Type::Object) {
            errors.push_back(context + ": segment entry must be a JSON object");
            result.segments.push_back(std::move(segment));
            continue;
        }

        bool type_ok = false;
        segment.type = readStringField(segment_json, "type", context, errors, type_ok);
        (void)type_ok; // "linear"/"crypt" and future types are all audited as intervals.

        bool offset_ok = false;
        segment.offset =
            readU64Field(segment_json, "offset", policy, context, errors, offset_ok);

        const json::Value* size_value = segment_json.find("size");
        if (size_value == nullptr) {
            errors.push_back(context + ": missing field 'size'");
        } else if (size_value->type == json::Type::String &&
                   size_value->string == "dynamic") {
            segment.dynamic = true;
            segment.end = volume_size;
            segment.interval_valid = true;
            result.regions.push_back(
                RegionInfo{"segment:" + id, segment.offset, volume_size});
        } else {
            bool size_ok = false;
            segment.size =
                readU64Field(segment_json, "size", policy, context, errors, size_ok);
            if (size_ok) {
                std::uint64_t end = 0;
                if (checkedEnd(segment.offset, segment.size, end)) {
                    segment.end = end;
                    segment.interval_valid = true;
                    result.regions.push_back(
                        RegionInfo{"segment:" + id, segment.offset, end});
                } else {
                    errors.push_back(context + ": offset " +
                                     std::to_string(segment.offset) + " + size " +
                                     std::to_string(segment.size) +
                                     " overflows uint64 address space");
                }
            }
        }

        bool cipher_ok = false;
        segment.encryption =
            readStringField(segment_json, "encryption", context, errors, cipher_ok);
        bool key_size_ok = false;
        segment.key_size =
            readU64Field(segment_json, "key_size", policy, context, errors, key_size_ok);

        if (cipher_ok) {
            const std::string& cipher = segment.encryption;
            if (cipher == "aes-xts-plain64") {
                if (!key_size_ok || segment.key_size != 64U) {
                    errors.push_back(context + ": cipher 'aes-xts-plain64' requires a "
                                     "512-bit XTS key (key_size=64 bytes), found key_size=" +
                                     (key_size_ok ? std::to_string(segment.key_size)
                                                  : std::string("<missing>")));
                }
            } else if (cipher == "aes-gcm-random") {
                if (!key_size_ok ||
                    (segment.key_size != 16U && segment.key_size != 24U &&
                     segment.key_size != 32U)) {
                    errors.push_back(context + ": authenticated cipher 'aes-gcm-random' "
                                     "requires an AES key of 16, 24 or 32 bytes, found " +
                                     (key_size_ok ? std::to_string(segment.key_size)
                                                  : std::string("<missing>")));
                }
            } else {
                std::string downgrade_hint;
                if (cipher.find("ecb") != std::string::npos) {
                    downgrade_hint = " (forbidden ECB mode: no tweaking/IV protection)";
                } else if (cipher.find("cbc") != std::string::npos) {
                    downgrade_hint = " (forbidden CBC/plain-IV downgrade)";
                }
                errors.push_back(context + ": cipher suite '" + cipher +
                                 "' is not allowed; policy permits only "
                                 "'aes-xts-plain64' with key_size=64 (512-bit) or "
                                 "'aes-gcm-random'" + downgrade_hint);
            }
        }

        result.segments.push_back(std::move(segment));
    }
}

void validateDigests(const json::Value& section, VerifyResult& result,
                     std::vector<std::string>& warnings) {
    result.digest_count = section.object.size();
    for (const auto& entry : section.object) {
        const std::string& id = entry.first;
        const json::Value& digest = entry.second;
        const std::string context = "digests." + id;
        if (digest.type != json::Type::Object) {
            warnings.push_back(context + ": digest entry is not a JSON object");
            continue;
        }
        const json::Value* type = digest.find("type");
        if (type == nullptr || type->type != json::Type::String) {
            warnings.push_back(context + ": missing string 'type'");
            continue;
        }
        if (type->string == "pbkdf2") {
            const json::Value* hash = digest.find("hash");
            if (hash != nullptr && hash->type == json::Type::String &&
                hash->string == "sha1") {
                warnings.push_back(context + ": master-key digest uses weak pbkdf2-sha1; "
                                             "consider upgrading the LUKS2 digest hash");
            }
        }
    }
}

void validateTokens(const json::Value& section, VerifyResult& result,
                    std::vector<std::string>& errors) {
    result.token_count = section.object.size();
    for (const auto& entry : section.object) {
        const std::string& id = entry.first;
        const json::Value& token = entry.second;
        if (token.type != json::Type::Object) {
            errors.push_back("tokens." + id + ": token entry must be a JSON object");
            continue;
        }
        const json::Value* type = token.find("type");
        if (type == nullptr || type->type != json::Type::String || type->string.empty()) {
            errors.push_back("tokens." + id + ": token requires a non-empty string 'type'");
        }
    }
}

void validateStringArray(const json::Value& array_value, const std::string& context,
                         std::vector<std::string>& errors) {
    if (array_value.type != json::Type::Array) {
        errors.push_back(context + " must be a JSON array of strings");
        return;
    }
    for (std::size_t i = 0; i < array_value.array.size(); ++i) {
        if (array_value.array[i].type != json::Type::String) {
            errors.push_back(context + "[" + std::to_string(i) +
                             "] must be a JSON string");
        }
    }
}

void validateConfig(const json::Value& config, const Policy& policy,
                    std::uint64_t expected_json_area_size, VerifyResult& result,
                    std::vector<std::string>& errors) {
    const json::Value* json_size = config.find("json_size");
    if (json_size != nullptr) {
        bool ok = false;
        result.config_json_size =
            readU64Field(config, "json_size", policy, "config", errors, ok);
        result.config_json_size_present = ok;
        if (ok && result.config_json_size != expected_json_area_size) {
            errors.push_back("config.json_size=" +
                             std::to_string(result.config_json_size) +
                             " contradicts hdr_size-4096=" +
                             std::to_string(expected_json_area_size) +
                             "; metadata size self-description is inconsistent");
        }
    }

    if (const json::Value* flags = config.find("flags"); flags != nullptr) {
        validateStringArray(*flags, "config.flags", errors);
    }
    if (const json::Value* requirements = config.find("requirements");
        requirements != nullptr) {
        validateStringArray(*requirements, "config.requirements", errors);
    }
}

void requireSection(const json::Value& root, const char* name,
                    std::vector<std::string>& errors, const json::Value*& section) {
    section = root.find(name);
    if (section == nullptr) {
        errors.push_back(std::string("JSON metadata missing required top-level section '") +
                         name + "'");
        return;
    }
    if (section->type != json::Type::Object) {
        errors.push_back(std::string("JSON metadata section '") + name +
                         "' must be a JSON object");
        section = nullptr;
    }
}

void validateRoot(const json::Value& root, const Policy& policy,
                  std::uint64_t hdr_size, std::uint64_t volume_size,
                  VerifyResult& result) {
    if (root.type != json::Type::Object) {
        result.errors.push_back("JSON metadata root must be a JSON object");
        return;
    }

    const json::Value* keyslots = nullptr;
    const json::Value* segments = nullptr;
    const json::Value* digests = nullptr;
    const json::Value* tokens = nullptr;
    const json::Value* config = nullptr;
    requireSection(root, "keyslots", result.errors, keyslots);
    requireSection(root, "segments", result.errors, segments);
    requireSection(root, "digests", result.errors, digests);
    requireSection(root, "tokens", result.errors, tokens);
    requireSection(root, "config", result.errors, config);

    if (config != nullptr) {
        validateConfig(*config, policy, hdr_size - kBinarySectorSize, result,
                       result.errors);
    }
    if (keyslots != nullptr) {
        validateKeyslots(*keyslots, policy, result, result.errors);
    }
    if (segments != nullptr) {
        validateSegments(*segments, policy, volume_size, result, result.errors);
    }
    if (digests != nullptr) {
        validateDigests(*digests, result, result.warnings);
    }
    if (tokens != nullptr) {
        validateTokens(*tokens, result, result.errors);
    }
}

void auditRegions(VerifyResult& result, std::uint64_t volume_size) {
    for (const RegionInfo& region : result.regions) {
        if (region.end < region.offset) {
            result.errors.push_back("physical region '" + region.label +
                                    "' has an inverted interval [offset=" +
                                    std::to_string(region.offset) + ", end=" +
                                    std::to_string(region.end) + ")");
        } else if (region.end > volume_size) {
            result.errors.push_back("physical region '" + region.label +
                                    "' [" + std::to_string(region.offset) + ", " +
                                    std::to_string(region.end) +
                                    ") falls outside the volume of size " +
                                    std::to_string(volume_size));
        }
    }

    for (std::size_t i = 0; i < result.regions.size(); ++i) {
        for (std::size_t j = i + 1; j < result.regions.size(); ++j) {
            const RegionInfo& a = result.regions[i];
            const RegionInfo& b = result.regions[j];
            if (a.end < a.offset || b.end < b.offset) {
                continue;
            }
            // Half-open intervals [offset, end): strict pairwise non-overlap.
            if (a.offset < b.end && b.offset < a.end) {
                result.errors.push_back(
                    "physical offset overlap detected between '" + a.label +
                        "' [" + std::to_string(a.offset) + ", " + std::to_string(a.end) +
                        ") and '" + b.label + "' [" + std::to_string(b.offset) + ", " +
                        std::to_string(b.end) +
                        "); keyslot/data/header regions must be strictly disjoint");
            }
        }
    }
}

} // namespace

std::array<std::uint8_t, 32> computeHeaderChecksum(
    const std::uint8_t binary_sector[kBinarySectorSize],
    const std::uint8_t* json_area, std::size_t json_area_length) {
    Sha256 hasher;
    // Binary sector with the csum field logically zeroed:
    //   [0, 448) header fields, [448, 512) zeroed csum, [512, 4096) padding.
    hasher.update(binary_sector, kOffsetChecksum);
    const std::uint8_t zero_checksum[kChecksumLength] = {};
    hasher.update(zero_checksum, kChecksumLength);
    hasher.update(binary_sector + kOffsetChecksum + kChecksumLength,
                   kBinarySectorSize - kOffsetChecksum - kChecksumLength);
    if (json_area != nullptr && json_area_length != 0) {
        hasher.update(json_area, json_area_length);
    }
    return hasher.finalize();
}

VerifyResult verifyMetadata(const std::uint8_t* data, std::size_t length,
                            std::uint64_t volume_size, const Policy& policy) {
    VerifyResult result;
    try {
        if (data == nullptr || length < kBinarySectorSize) {
            result.errors.push_back(
                "primary LUKS2 header: input too short; need at least 4096 bytes of "
                "binary header, have " + std::to_string(length));
            result.valid = false;
            return result;
        }

        parseBinarySector(data, length, 0, false, result.primary, result.errors,
                         result.warnings);

        const std::uint64_t hdr_size = result.primary.hdr_size;
        const bool hdr_valid = result.primary.hdr_size_valid;
        std::string primary_json;
        std::string backup_json;

        if (hdr_valid) {
            const std::size_t json_length =
                static_cast<std::size_t>(hdr_size - kBinarySectorSize);

            if (length >= static_cast<std::size_t>(hdr_size)) {
                verifyCopyChecksum(data, length, 0, result.primary, result.errors);
                const std::string primary_area(
                    reinterpret_cast<const char*>(data + kBinarySectorSize), json_length);
                primary_json = jsonDocumentPrefix(primary_area);
                if (!jsonAreaTailZeroed(primary_area)) {
                    result.warnings.push_back(
                        "primary JSON area unused remainder is not zero-filled");
                }
            } else {
                result.errors.push_back(
                    "primary header/JSON area truncated: need " +
                    std::to_string(hdr_size) + " bytes for the primary copy, have " +
                    std::to_string(length));
            }
            result.regions.push_back(RegionInfo{"primary-header", 0, hdr_size});

            result.backup_present = true;
            const std::uint64_t backup_base = hdr_size;
            const std::size_t backup_sector_available =
                length >= static_cast<std::size_t>(backup_base)
                    ? length - static_cast<std::size_t>(backup_base)
                    : 0;
            if (backup_sector_available >= kBinarySectorSize) {
                parseBinarySector(
                    data + static_cast<std::size_t>(backup_base),
                    backup_sector_available, backup_base, true, result.backup,
                    result.errors, result.warnings);
            } else {
                result.errors.push_back(
                    "backup LUKS2 header at offset " + std::to_string(backup_base) +
                    " is truncated: need a 4096-byte binary sector, have " +
                    std::to_string(backup_sector_available));
            }

            const std::size_t both_copies_length =
                static_cast<std::size_t>(backup_base + hdr_size);
            if (length >= both_copies_length) {
                verifyCopyChecksum(data, length, backup_base, result.backup,
                                  result.errors);
                const std::string backup_area(
                    reinterpret_cast<const char*>(
                        data + static_cast<std::size_t>(backup_base) + kBinarySectorSize),
                    json_length);
                backup_json = jsonDocumentPrefix(backup_area);
                if (!jsonAreaTailZeroed(backup_area)) {
                    result.warnings.push_back(
                        "backup JSON area unused remainder is not zero-filled");
                }
                result.regions.push_back(
                    RegionInfo{"backup-header", backup_base, backup_base + hdr_size});
            } else if (result.backup.magic_ok) {
                result.errors.push_back(
                    "backup JSON area truncated: need " +
                    std::to_string(both_copies_length) +
                    " bytes to cover both complete header copies, have " +
                    std::to_string(length));
            }
        }

        // Main/backup divergence checks.
        if (result.backup_present && result.backup.magic_ok) {
            if (result.backup.hdr_size != result.primary.hdr_size) {
                result.errors.push_back(
                    "primary/backup hdr_size divergence: primary hdr_size=" +
                    std::to_string(result.primary.hdr_size) + " but backup hdr_size=" +
                    std::to_string(result.backup.hdr_size));
            }
            if (result.backup.seqid != result.primary.seqid) {
                result.errors.push_back(
                    "backup header seqid conflict: primary seqid=" +
                    std::to_string(result.primary.seqid) + " vs backup seqid=" +
                    std::to_string(result.backup.seqid) +
                    "; the two redundant headers disagree and must not be mapped");
            }
            if (result.backup.uuid != result.primary.uuid) {
                result.errors.push_back(
                    "primary/backup uuid divergence: primary uuid='" +
                    result.primary.uuid + "' vs backup uuid='" + result.backup.uuid + "'");
            }
            if (!primary_json.empty() && !backup_json.empty() &&
                trimTrailingWhitespace(primary_json) != trimTrailingWhitespace(backup_json)) {
                result.errors.push_back(
                    "primary and backup JSON metadata areas contain divergent content");
            }
        }

        if (!primary_json.empty()) {
            try {
                const json::Value root = json::parse(primary_json, policy.max_json_depth);
                validateRoot(root, policy, hdr_size, volume_size, result);
            } catch (const json::JsonError& e) {
                result.errors.push_back("strict JSON metadata parse failed: " +
                                        std::string(e.what()));
            }
        }

        auditRegions(result, volume_size);

        result.valid = result.errors.empty();
        return result;
    } catch (const std::exception& e) {
        result.errors.push_back(std::string("LUKS2 verifier internal error: ") + e.what());
        result.valid = false;
        return result;
    }
}

VerifyResult verifyFile(const std::string& path, const Policy& policy,
                       std::uint64_t volume_size_override) {
    std::error_code error_code;
    const std::uintmax_t file_size = std::filesystem::file_size(path, error_code);
    if (error_code) {
        return makeErrorResult("cannot stat LUKS2 image file '" + path + "': " +
                              error_code.message());
    }

    const std::uint64_t volume_size =
        volume_size_override != 0
            ? volume_size_override
            : static_cast<std::uint64_t>(file_size);

    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return makeErrorResult("cannot open LUKS2 image file '" + path + "'");
    }

    std::array<char, kBinarySectorSize> head{};
    input.read(head.data(), static_cast<std::streamsize>(kBinarySectorSize));
    const std::streamsize head_read = input.gcount();
    if (head_read < static_cast<std::streamsize>(kBinarySectorSize)) {
        return verifyMetadata(reinterpret_cast<const std::uint8_t*>(head.data()),
                              static_cast<std::size_t>(head_read >= 0 ? head_read : 0),
                              volume_size, policy);
    }

    const std::uint64_t first_hdr_size =
        loadLe64(reinterpret_cast<const std::uint8_t*>(head.data()) + kOffsetHdrSize);
    const bool header_size_plausible =
        first_hdr_size >= kHeaderSizeMin && first_hdr_size <= kHeaderSizeMax &&
        isPowerOfTwo(first_hdr_size);
    const std::size_t prefix_length =
        header_size_plausible ? static_cast<std::size_t>(2U * first_hdr_size)
                              : kBinarySectorSize;

    std::vector<std::uint8_t> prefix(prefix_length);
    input.clear();
    input.seekg(0, std::ios::beg);
    input.read(reinterpret_cast<char*>(prefix.data()),
               static_cast<std::streamsize>(prefix_length));
    std::streamsize actual_read = input.gcount();
    if (actual_read < 0) {
        actual_read = 0;
    }

    return verifyMetadata(prefix.data(), static_cast<std::size_t>(actual_read),
                          volume_size, policy);
}

std::string formatReport(const VerifyResult& result) {
    std::ostringstream out;
    out << (result.valid ? "[ACCEPT] LUKS2 metadata passed all security checks\n"
                         : "[REJECT] LUKS2 metadata failed security checks\n");

    out << "primary header: base=0 magic=" << (result.primary.magic_ok ? "LUKS" : "BAD")
        << " version=" << result.primary.version
        << " hdr_size=" << result.primary.hdr_size
        << " seqid=" << result.primary.seqid
        << " uuid=" << result.primary.uuid
        << " hdr_offset=" << result.primary.hdr_offset
        << " checksum=" << (result.primary.checksum_valid ? "ok" : "INVALID") << "\n";
    if (result.backup_present) {
        out << "backup header:  base=" << result.backup.base_offset
            << " magic=" << (result.backup.magic_ok ? "SKUL" : "BAD")
            << " version=" << result.backup.version
            << " hdr_size=" << result.backup.hdr_size
            << " seqid=" << result.backup.seqid
            << " uuid=" << result.backup.uuid
            << " hdr_offset=" << result.backup.hdr_offset
            << " checksum=" << (result.backup.checksum_valid ? "ok" : "INVALID") << "\n";
    }

    out << "keyslots: " << result.keyslots.size()
        << " (digests=" << result.digest_count << ", tokens=" << result.token_count
        << ")\n";
    for (const KeyslotInfo& slot : result.keyslots) {
        out << "  - keyslot " << slot.id << " type=" << slot.type
            << " kdf=" << slot.kdf_type;
        if (slot.kdf_type == "argon2id") {
            out << " time=" << slot.kdf_time << " memoryKiB=" << slot.kdf_memory_kib
                << " threads=" << slot.kdf_threads;
        } else if (!slot.kdf_hash.empty()) {
            out << " hash=" << slot.kdf_hash << " iterations=" << slot.kdf_iterations;
        }
        out << " area=[" << slot.offset << ", " << slot.end << ")\n";
    }

    out << "segments: " << result.segments.size() << "\n";
    for (const SegmentInfo& segment : result.segments) {
        out << "  - segment " << segment.id << " type=" << segment.type
            << " cipher=" << segment.encryption << " keySize=" << segment.key_size
            << " interval=[" << segment.offset << ", " << segment.end << ")"
            << (segment.dynamic ? " (dynamic)" : "") << "\n";
    }

    out << "audited regions: " << result.regions.size() << "\n";
    for (const RegionInfo& region : result.regions) {
        out << "  * " << region.label << " [" << region.offset << ", " << region.end
            << ")\n";
    }

    for (const std::string& warning : result.warnings) {
        out << "WARNING: " << warning << "\n";
    }
    for (const std::string& error : result.errors) {
        out << "ERROR: " << error << "\n";
    }
    return out.str();
}

} // namespace luks2guard
