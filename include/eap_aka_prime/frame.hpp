#pragma once

#include "eap_aka_prime/common.hpp"

#include <cstdint>
#include <vector>

namespace eapaka {

constexpr Byte kEapAkaPrimeType = 0x32;
constexpr std::size_t kEapAkaHeaderSize = 8;
constexpr std::size_t kMacLength = 16;
constexpr std::size_t kRandLength = 16;
constexpr std::size_t kAutnLength = 16;
constexpr std::size_t kAutsLength = 14;

enum class EapCode : Byte {
    Request = 1,
    Response = 2,
    Success = 3,
    Failure = 4,
};

enum class AkaSubtype : Byte {
    Challenge = 1,
    Reject = 2,
    SyncFailure = 4,
    Identity = 5,
    Notification = 12,
    ClientError = 14,
};

enum class AttributeType : Byte {
    Rand = 1,
    Autn = 2,
    Res = 3,
    Auts = 4,
    Padding = 6,
    Mac = 11,
    Notification = 12,
    Identity = 14,
    ClientErrorCode = 22,
    KdfInput = 23,
    Kdf = 24,
};

struct Attribute {
    Byte type = 0;
    Byte length_words = 0;
    Bytes value;
    std::size_t offset = 0;
};

struct ParsedFrame {
    Byte code = 0;
    Byte identifier = 0;
    Byte subtype = 0;
    std::uint16_t eap_length = 0;
    std::uint16_t reserved = 0;
    Bytes wire;
    std::vector<Attribute> attributes;

    const Attribute* find(Byte type) const;
    std::vector<const Attribute*> find_all(Byte type) const;
    const Attribute* rand() const { return find(static_cast<Byte>(AttributeType::Rand)); }
    const Attribute* autn() const { return find(static_cast<Byte>(AttributeType::Autn)); }
    const Attribute* res() const { return find(static_cast<Byte>(AttributeType::Res)); }
    const Attribute* auts() const { return find(static_cast<Byte>(AttributeType::Auts)); }
    const Attribute* mac() const { return find(static_cast<Byte>(AttributeType::Mac)); }
    const Attribute* kdf_input() const { return find(static_cast<Byte>(AttributeType::KdfInput)); }
    std::vector<const Attribute*> kdfs() const {
        return find_all(static_cast<Byte>(AttributeType::Kdf));
    }
};

struct DecodeOptions {
    bool require_known_subtype = true;
    bool validate_known_padding = true;
    bool reject_duplicate_protected = true;
    std::size_t max_frame_bytes = 65535;
};

Status decode_frame(ByteView wire, ParsedFrame& frame,
                    const DecodeOptions& options = {});

bool is_known_subtype(Byte subtype);

class FrameEncoder {
public:
    FrameEncoder(Byte code, Byte identifier, AkaSubtype subtype);
    FrameEncoder(EapCode code, Byte identifier, AkaSubtype subtype)
        : FrameEncoder(static_cast<Byte>(code), identifier, subtype) {}

    FrameEncoder& add_attribute(Byte type, ByteView value);
    FrameEncoder& add_attribute(AttributeType type, ByteView value) {
        return add_attribute(static_cast<Byte>(type), value);
    }
    FrameEncoder& add_u16_attribute(AttributeType type, std::uint16_t value);
    FrameEncoder& add_kdf(std::uint16_t kdf);
    FrameEncoder& add_kdf_input(ByteView network_name);
    FrameEncoder& add_kdf_input(const std::string& network_name);
    FrameEncoder& add_identity(ByteView identity);
    FrameEncoder& add_identity(const std::string& identity);
    FrameEncoder& add_mac_placeholder();

    Bytes finish();
    const Bytes& bytes() const { return wire_; }

private:
    Bytes wire_;
    bool finished_ = false;
};

Bytes build_eap_success(Byte identifier);
Bytes build_eap_failure(Byte identifier);
Bytes build_sync_failure_frame(Byte identifier, ByteView auts);
Bytes build_reject_frame(Byte identifier);
Bytes build_client_error_frame(Byte identifier, std::uint16_t error_code);
Bytes build_notification_frame(Byte identifier, std::uint16_t notification_code,
                               bool request = false);

Status patch_mac(Bytes& frame, ByteView mac);
Status zero_mac_value(Bytes& frame);
Status mac_value_span(ByteView frame, ByteView& mac_out);

Status parse_kdf_input(ByteView attribute_value, Bytes& network_name);
Status parse_kdf_attributes(const ParsedFrame& frame, std::vector<std::uint16_t>& kdfs);

std::size_t attribute_wire_length(Byte length_words);
std::size_t padded_attribute_total(std::size_t semantic_value_length);

}  // namespace eapaka
