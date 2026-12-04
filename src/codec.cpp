#include "gpsk/gpsk.h"

#include <algorithm>
#include <cstring>

namespace gpsk {
namespace {

constexpr std::size_t kCiphersuiteLen = 6;

class Reader {
public:
    explicit Reader(const Bytes& packet)
        : data_(packet.data()), size_(packet.size()) {}

    bool u8(std::uint8_t& value, Error& error) {
        if (remaining() < 1) {
            error = Error::Truncated;
            return false;
        }
        value = data_[pos_++];
        return true;
    }

    bool u16(std::uint16_t& value, Error& error) {
        if (remaining() < 2) {
            error = Error::Truncated;
            return false;
        }
        value = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(data_[pos_]) << 8) |
            static_cast<std::uint16_t>(data_[pos_ + 1]));
        pos_ += 2;
        return true;
    }

    bool bytes(std::size_t len, Bytes& out, Error& error) {
        if (len > remaining()) {
            error = Error::LengthOverflow;
            return false;
        }
        out.assign(data_ + pos_, data_ + pos_ + len);
        pos_ += len;
        return true;
    }

    bool view(std::size_t len, const std::uint8_t*& out, Error& error) {
        if (len > remaining()) {
            error = Error::LengthOverflow;
            return false;
        }
        out = data_ + pos_;
        pos_ += len;
        return true;
    }

    std::size_t remaining() const { return size_ - pos_; }
    std::size_t pos() const { return pos_; }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t pos_ = 0;
};

void put_u16(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffU));
    out.push_back(static_cast<std::uint8_t>(value & 0xffU));
}

bool put_length_prefixed(Bytes& out,
                         const Bytes& value,
                         bool reject_empty,
                         Error& error) {
    if (reject_empty && value.empty()) {
        error = Error::EmptyIdentity;
        return false;
    }
    if (value.size() > 0xffffU) {
        error = Error::LengthOverflow;
        return false;
    }
    put_u16(out, static_cast<std::uint16_t>(value.size()));
    out.insert(out.end(), value.begin(), value.end());
    return true;
}

bool put_suite_list(Bytes& out,
                    const std::vector<CipherSuite>& suites,
                    Error& error) {
    if (suites.empty()) {
        error = Error::InvalidCiphersuiteList;
        return false;
    }
    const std::size_t bytes = suites.size() * kCiphersuiteLen;
    if (bytes > 0xffffU) {
        error = Error::LengthOverflow;
        return false;
    }
    put_u16(out, static_cast<std::uint16_t>(bytes));
    for (const auto& suite : suites) {
        const Bytes encoded = encode_ciphersuite(suite);
        out.insert(out.end(), encoded.begin(), encoded.end());
    }
    return true;
}

bool read_id(Reader& reader, Bytes& out, Error& error) {
    std::uint16_t length = 0;
    if (!reader.u16(length, error)) {
        return false;
    }
    if (length == 0) {
        error = Error::EmptyIdentity;
        return false;
    }
    return reader.bytes(length, out, error);
}

bool read_suite_list(Reader& reader,
                     std::vector<CipherSuite>& out,
                     Error& error) {
    std::uint16_t length = 0;
    if (!reader.u16(length, error)) {
        return false;
    }
    if (length == 0 || length % kCiphersuiteLen != 0) {
        error = Error::InvalidCiphersuiteList;
        return false;
    }
    if (length > reader.remaining()) {
        error = Error::LengthOverflow;
        return false;
    }

    out.clear();
    out.reserve(length / kCiphersuiteLen);
    for (std::size_t offset = 0; offset < length; offset += kCiphersuiteLen) {
        const std::uint8_t* encoded = nullptr;
        if (!reader.view(kCiphersuiteLen, encoded, error)) {
            return false;
        }
        const auto decoded = decode_ciphersuite(encoded, kCiphersuiteLen);
        if (!decoded) {
            error = decoded.error;
            return false;
        }
        out.push_back(decoded.value);
    }
    return true;
}

bool read_rand(Reader& reader,
               std::array<std::uint8_t, kRandLen>& out,
               Error& error) {
    Bytes value;
    if (!reader.bytes(kRandLen, value, error)) {
        return false;
    }
    std::memcpy(out.data(), value.data(), kRandLen);
    return true;
}

bool read_payload(Reader& reader, Bytes& out, Error& error) {
    std::uint16_t length = 0;
    if (!reader.u16(length, error)) {
        return false;
    }
    return reader.bytes(length, out, error);
}

bool read_trailing_mac(Reader& reader,
                       std::size_t mac_len,
                       Bytes& mac,
                       Error& error) {
    if (mac_len == 0) {
        error = Error::InvalidMacLength;
        return false;
    }
    if (reader.remaining() < mac_len) {
        error = Error::Truncated;
        return false;
    }
    if (reader.remaining() > mac_len) {
        error = Error::TrailingBytes;
        return false;
    }
    return reader.bytes(mac_len, mac, error);
}

bool build_gpsk2_fields(const Gpsk2& message, Bytes& out, Error& error) {
    out.clear();
    if (!put_length_prefixed(out, message.id_client, true, error) ||
        !put_length_prefixed(out, message.id_server, true, error)) {
        return false;
    }
    out.insert(out.end(), message.rand_client.begin(), message.rand_client.end());
    out.insert(out.end(), message.rand_server.begin(), message.rand_server.end());
    if (!put_suite_list(out, message.csuite_list, error)) {
        return false;
    }
    const Bytes selected = encode_ciphersuite(message.csuite_sel);
    out.insert(out.end(), selected.begin(), selected.end());
    return put_length_prefixed(out, message.pd_payload_1, false, error);
}

bool build_gpsk3_fields(const Gpsk3& message, Bytes& out, Error& error) {
    out.clear();
    out.insert(out.end(), message.rand_client.begin(), message.rand_client.end());
    out.insert(out.end(), message.rand_server.begin(), message.rand_server.end());
    if (!put_length_prefixed(out, message.id_server, true, error)) {
        return false;
    }
    const Bytes selected = encode_ciphersuite(message.csuite_sel);
    out.insert(out.end(), selected.begin(), selected.end());
    return put_length_prefixed(out, message.pd_payload_2, false, error);
}

bool build_gpsk4_fields(const Gpsk4& message, Bytes& out, Error& error) {
    out.clear();
    return put_length_prefixed(out, message.pd_payload_3, false, error);
}

} // namespace

bool ciphersuite_supported(const CipherSuite& suite) noexcept {
    return suite == kAesCmac128;
}

std::size_t ciphersuite_mac_length(const CipherSuite& suite) noexcept {
    if (suite.vendor != kIetfVendor) {
        return 0;
    }
    if (suite.specifier == kAesCmac128Specifier) {
        return kMacLen;
    }
    if (suite.specifier == kHmacSha256Specifier) {
        return 32;
    }
    return 0;
}

std::string_view error_name(Error error) noexcept {
    switch (error) {
    case Error::None: return "none";
    case Error::InvalidConfiguration: return "invalid configuration";
    case Error::InvalidOpcode: return "invalid opcode";
    case Error::Truncated: return "truncated packet";
    case Error::LengthOverflow: return "length beyond packet";
    case Error::TrailingBytes: return "trailing bytes";
    case Error::EmptyIdentity: return "empty identity";
    case Error::InvalidCiphersuiteList: return "invalid ciphersuite list";
    case Error::InvalidCiphersuite: return "invalid ciphersuite";
    case Error::CiphersuiteListMismatch: return "ciphersuite list mismatch";
    case Error::CiphersuiteNotOffered: return "ciphersuite not offered";
    case Error::CiphersuiteNotAllowed: return "ciphersuite not allowed by policy";
    case Error::UnsupportedCiphersuite: return "unsupported ciphersuite";
    case Error::RandomReflection: return "random reflection";
    case Error::NonceMismatch: return "nonce mismatch";
    case Error::IdentityMismatch: return "identity mismatch";
    case Error::MacVerificationFailed: return "MAC verification failed";
    case Error::PayloadTooLarge: return "payload too large";
    case Error::InvalidMacLength: return "invalid MAC length";
    case Error::UnexpectedMessage: return "unexpected message";
    case Error::ReplayDetected: return "replay detected";
    case Error::CryptoFailure: return "cryptographic failure";
    }
    return "unknown";
}

Bytes encode_ciphersuite(const CipherSuite& suite) {
    Bytes out(6);
    out[0] = static_cast<std::uint8_t>((suite.vendor >> 24) & 0xffU);
    out[1] = static_cast<std::uint8_t>((suite.vendor >> 16) & 0xffU);
    out[2] = static_cast<std::uint8_t>((suite.vendor >> 8) & 0xffU);
    out[3] = static_cast<std::uint8_t>(suite.vendor & 0xffU);
    out[4] = static_cast<std::uint8_t>((suite.specifier >> 8) & 0xffU);
    out[5] = static_cast<std::uint8_t>(suite.specifier & 0xffU);
    return out;
}

Result<CipherSuite> decode_ciphersuite(const std::uint8_t* data, std::size_t len) {
    if (data == nullptr || len != kCiphersuiteLen) {
        return Result<CipherSuite>::failure(Error::InvalidCiphersuite);
    }
    CipherSuite suite;
    suite.vendor =
        (static_cast<std::uint32_t>(data[0]) << 24) |
        (static_cast<std::uint32_t>(data[1]) << 16) |
        (static_cast<std::uint32_t>(data[2]) << 8) |
        static_cast<std::uint32_t>(data[3]);
    suite.specifier = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[4]) << 8) |
        static_cast<std::uint16_t>(data[5]));
    return Result<CipherSuite>::success(suite);
}

Bytes gpsk2_mac_input(const Gpsk2& message) {
    Bytes out;
    Error error = Error::None;
    if (!build_gpsk2_fields(message, out, error)) {
        return {};
    }
    return out;
}

Bytes gpsk3_mac_input(const Gpsk3& message) {
    Bytes out;
    Error error = Error::None;
    if (!build_gpsk3_fields(message, out, error)) {
        return {};
    }
    return out;
}

Bytes gpsk4_mac_input(const Gpsk4& message) {
    Bytes out;
    Error error = Error::None;
    if (!build_gpsk4_fields(message, out, error)) {
        return {};
    }
    return out;
}

Result<Bytes> encode_gpsk1(const Gpsk1& message) {
    Error error = Error::None;
    Bytes out;
    if (!put_length_prefixed(out, message.id_server, true, error)) {
        return Result<Bytes>::failure(error);
    }
    out.insert(out.end(), message.rand_server.begin(), message.rand_server.end());
    if (!put_suite_list(out, message.csuite_list, error)) {
        return Result<Bytes>::failure(error);
    }

    Bytes packet;
    packet.reserve(out.size() + 1);
    packet.push_back(static_cast<std::uint8_t>(Opcode::Gpsk1));
    packet.insert(packet.end(), out.begin(), out.end());
    return Result<Bytes>::success(std::move(packet));
}

Result<Gpsk1> decode_gpsk1(const Bytes& packet) {
    Reader reader(packet);
    std::uint8_t opcode = 0;
    Error error = Error::None;
    if (!reader.u8(opcode, error)) {
        return Result<Gpsk1>::failure(error);
    }
    if (opcode != static_cast<std::uint8_t>(Opcode::Gpsk1)) {
        return Result<Gpsk1>::failure(Error::InvalidOpcode);
    }

    Gpsk1 message;
    if (!read_id(reader, message.id_server, error) ||
        !read_rand(reader, message.rand_server, error) ||
        !read_suite_list(reader, message.csuite_list, error)) {
        return Result<Gpsk1>::failure(error);
    }
    if (reader.remaining() != 0) {
        return Result<Gpsk1>::failure(Error::TrailingBytes);
    }
    return Result<Gpsk1>::success(std::move(message));
}

Result<Bytes> encode_gpsk2(const Gpsk2& message) {
    Error error = Error::None;
    Bytes fields;
    if (!build_gpsk2_fields(message, fields, error)) {
        return Result<Bytes>::failure(error);
    }
    const std::size_t expected_mac = ciphersuite_mac_length(message.csuite_sel);
    if (expected_mac == 0) {
        return Result<Bytes>::failure(Error::UnsupportedCiphersuite);
    }
    if (message.mac_server.size() != expected_mac) {
        return Result<Bytes>::failure(Error::InvalidMacLength);
    }

    Bytes packet;
    packet.reserve(fields.size() + message.mac_server.size() + 1);
    packet.push_back(static_cast<std::uint8_t>(Opcode::Gpsk2));
    packet.insert(packet.end(), fields.begin(), fields.end());
    packet.insert(packet.end(), message.mac_server.begin(), message.mac_server.end());
    return Result<Bytes>::success(std::move(packet));
}

Result<Gpsk2> decode_gpsk2(const Bytes& packet) {
    Reader reader(packet);
    std::uint8_t opcode = 0;
    Error error = Error::None;
    if (!reader.u8(opcode, error)) {
        return Result<Gpsk2>::failure(error);
    }
    if (opcode != static_cast<std::uint8_t>(Opcode::Gpsk2)) {
        return Result<Gpsk2>::failure(Error::InvalidOpcode);
    }

    const std::size_t covered_start = reader.pos();
    Gpsk2 message;
    if (!read_id(reader, message.id_client, error) ||
        !read_id(reader, message.id_server, error) ||
        !read_rand(reader, message.rand_client, error) ||
        !read_rand(reader, message.rand_server, error) ||
        !read_suite_list(reader, message.csuite_list, error)) {
        return Result<Gpsk2>::failure(error);
    }

    const std::uint8_t* selected = nullptr;
    if (!reader.view(kCiphersuiteLen, selected, error)) {
        return Result<Gpsk2>::failure(error);
    }
    const auto decoded_suite = decode_ciphersuite(selected, kCiphersuiteLen);
    if (!decoded_suite) {
        return Result<Gpsk2>::failure(decoded_suite.error);
    }
    message.csuite_sel = decoded_suite.value;

    const std::size_t mac_len = ciphersuite_mac_length(message.csuite_sel);
    if (mac_len == 0) {
        return Result<Gpsk2>::failure(Error::UnsupportedCiphersuite);
    }
    if (!read_payload(reader, message.pd_payload_1, error)) {
        return Result<Gpsk2>::failure(error);
    }
    const std::size_t covered_end = reader.pos();
    if (!read_trailing_mac(reader, mac_len, message.mac_server, error)) {
        return Result<Gpsk2>::failure(error);
    }

    message.mac_input.assign(packet.begin() + static_cast<std::ptrdiff_t>(covered_start),
                             packet.begin() + static_cast<std::ptrdiff_t>(covered_end));
    return Result<Gpsk2>::success(std::move(message));
}

Result<Bytes> encode_gpsk3(const Gpsk3& message) {
    Error error = Error::None;
    Bytes fields;
    if (!build_gpsk3_fields(message, fields, error)) {
        return Result<Bytes>::failure(error);
    }
    const std::size_t expected_mac = ciphersuite_mac_length(message.csuite_sel);
    if (expected_mac == 0) {
        return Result<Bytes>::failure(Error::UnsupportedCiphersuite);
    }
    if (message.mac_client.size() != expected_mac) {
        return Result<Bytes>::failure(Error::InvalidMacLength);
    }

    Bytes packet;
    packet.reserve(fields.size() + message.mac_client.size() + 1);
    packet.push_back(static_cast<std::uint8_t>(Opcode::Gpsk3));
    packet.insert(packet.end(), fields.begin(), fields.end());
    packet.insert(packet.end(), message.mac_client.begin(), message.mac_client.end());
    return Result<Bytes>::success(std::move(packet));
}

Result<Gpsk3> decode_gpsk3(const Bytes& packet) {
    Reader reader(packet);
    std::uint8_t opcode = 0;
    Error error = Error::None;
    if (!reader.u8(opcode, error)) {
        return Result<Gpsk3>::failure(error);
    }
    if (opcode != static_cast<std::uint8_t>(Opcode::Gpsk3)) {
        return Result<Gpsk3>::failure(Error::InvalidOpcode);
    }

    const std::size_t covered_start = reader.pos();
    Gpsk3 message;
    if (!read_rand(reader, message.rand_client, error) ||
        !read_rand(reader, message.rand_server, error) ||
        !read_id(reader, message.id_server, error)) {
        return Result<Gpsk3>::failure(error);
    }

    const std::uint8_t* selected = nullptr;
    if (!reader.view(kCiphersuiteLen, selected, error)) {
        return Result<Gpsk3>::failure(error);
    }
    const auto decoded_suite = decode_ciphersuite(selected, kCiphersuiteLen);
    if (!decoded_suite) {
        return Result<Gpsk3>::failure(decoded_suite.error);
    }
    message.csuite_sel = decoded_suite.value;

    const std::size_t mac_len = ciphersuite_mac_length(message.csuite_sel);
    if (mac_len == 0) {
        return Result<Gpsk3>::failure(Error::UnsupportedCiphersuite);
    }
    if (!read_payload(reader, message.pd_payload_2, error)) {
        return Result<Gpsk3>::failure(error);
    }
    const std::size_t covered_end = reader.pos();
    if (!read_trailing_mac(reader, mac_len, message.mac_client, error)) {
        return Result<Gpsk3>::failure(error);
    }

    message.mac_input.assign(packet.begin() + static_cast<std::ptrdiff_t>(covered_start),
                             packet.begin() + static_cast<std::ptrdiff_t>(covered_end));
    return Result<Gpsk3>::success(std::move(message));
}

Result<Bytes> encode_gpsk4(const Gpsk4& message) {
    Error error = Error::None;
    Bytes fields;
    if (!build_gpsk4_fields(message, fields, error)) {
        return Result<Bytes>::failure(error);
    }
    if (message.mac_client.size() != kMacLen &&
        message.mac_client.size() != 32) {
        return Result<Bytes>::failure(Error::InvalidMacLength);
    }

    Bytes packet;
    packet.reserve(fields.size() + message.mac_client.size() + 1);
    packet.push_back(static_cast<std::uint8_t>(Opcode::Gpsk4));
    packet.insert(packet.end(), fields.begin(), fields.end());
    packet.insert(packet.end(), message.mac_client.begin(), message.mac_client.end());
    return Result<Bytes>::success(std::move(packet));
}

Result<Gpsk4> decode_gpsk4(const Bytes& packet, std::size_t mac_len) {
    Reader reader(packet);
    std::uint8_t opcode = 0;
    Error error = Error::None;
    if (!reader.u8(opcode, error)) {
        return Result<Gpsk4>::failure(error);
    }
    if (opcode != static_cast<std::uint8_t>(Opcode::Gpsk4)) {
        return Result<Gpsk4>::failure(Error::InvalidOpcode);
    }

    const std::size_t covered_start = reader.pos();
    Gpsk4 message;
    if (!read_payload(reader, message.pd_payload_3, error)) {
        return Result<Gpsk4>::failure(error);
    }
    const std::size_t covered_end = reader.pos();
    if (!read_trailing_mac(reader, mac_len, message.mac_client, error)) {
        return Result<Gpsk4>::failure(error);
    }

    message.mac_input.assign(packet.begin() + static_cast<std::ptrdiff_t>(covered_start),
                             packet.begin() + static_cast<std::ptrdiff_t>(covered_end));
    return Result<Gpsk4>::success(std::move(message));
}

} // namespace gpsk
