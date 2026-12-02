#include "zrtp/messages.hpp"

#include <algorithm>

namespace zrtp {

namespace {

constexpr std::uint32_t kHelloDefinedMask = 0x700FFFFFu;
constexpr std::size_t kHelloFixedSize = 4 + 16 + 32 + 12 + 4;
constexpr std::size_t kCommitPayloadSize = 32 + 12 + 4 * 5 + 32 + 8;

std::string fourcc(ByteView payload, std::size_t offset, bool* ok) {
    if (offset + 4 > payload.size()) {
        *ok = false;
        return {};
    }
    for (std::size_t i = 0; i < 4; ++i) {
        const std::uint8_t value = payload[offset + i];
        if (value < 0x20u || value > 0x7Eu) {
            *ok = false;
            return {};
        }
    }
    *ok = true;
    return std::string(reinterpret_cast<const char*>(payload.data() + offset), 4);
}

Result<std::vector<std::string>> parse_suite_list(ByteView payload,
                                                  std::size_t& offset,
                                                  std::uint8_t count) {
    std::vector<std::string> result;
    result.reserve(count);
    for (std::uint8_t i = 0; i < count; ++i) {
        bool ok = false;
        std::string algorithm = fourcc(payload, offset, &ok);
        if (!ok) {
            return Result<std::vector<std::string>>::failure(
                ErrorCode::SuiteListOverflow,
                "variable-length algorithm list runs past the message boundary",
                offset);
        }
        result.push_back(std::move(algorithm));
        offset += 4;
    }
    return Result<std::vector<std::string>>::success(std::move(result));
}

void copy_array(ByteView source, std::uint8_t* destination, std::size_t size) {
    std::copy(source.begin(), source.begin() + static_cast<std::ptrdiff_t>(size),
              destination);
}

bool valid_mac_input(const Packet& packet, std::size_t trailing_mac_size,
                     Bytes& input) {
    if (packet.message.size() < trailing_mac_size) {
        return false;
    }
    input.assign(packet.message.begin(),
                 packet.message.end() -
                     static_cast<std::ptrdiff_t>(trailing_mac_size));
    return true;
}

}  // namespace

HelloFlags decode_hello_flags(std::uint32_t word) {
    HelloFlags flags;
    flags.passive = (word & kHelloFlagPassive) != 0;
    flags.mitm = (word & kHelloFlagMitm) != 0;
    flags.sas = (word & kHelloFlagSas) != 0;
    flags.hash_count = static_cast<std::uint8_t>((word >> 16) & 0x0Fu);
    flags.cipher_count = static_cast<std::uint8_t>((word >> 12) & 0x0Fu);
    flags.auth_count = static_cast<std::uint8_t>((word >> 8) & 0x0Fu);
    flags.key_agreement_count = static_cast<std::uint8_t>((word >> 4) & 0x0Fu);
    flags.sas_count = static_cast<std::uint8_t>(word & 0x0Fu);
    return flags;
}

Result<std::uint32_t> encode_hello_flags(const HelloFlags& flags) {
    if (flags.hash_count > 7 || flags.cipher_count > 7 ||
        flags.auth_count > 7 || flags.key_agreement_count > 7 ||
        flags.sas_count > 7) {
        return Result<std::uint32_t>::failure(
            ErrorCode::SuiteListOverflow,
            "Hello algorithm list count exceeds the RFC range 0..7");
    }
    std::uint32_t word = 0;
    if (flags.passive) word |= kHelloFlagPassive;
    if (flags.mitm) word |= kHelloFlagMitm;
    if (flags.sas) word |= kHelloFlagSas;
    word |= static_cast<std::uint32_t>(flags.hash_count & 0x0Fu) << 16;
    word |= static_cast<std::uint32_t>(flags.cipher_count & 0x0Fu) << 12;
    word |= static_cast<std::uint32_t>(flags.auth_count & 0x0Fu) << 8;
    word |= static_cast<std::uint32_t>(flags.key_agreement_count & 0x0Fu) << 4;
    word |= static_cast<std::uint32_t>(flags.sas_count & 0x0Fu);
    return Result<std::uint32_t>::success(word);
}

Result<HelloMessage> parse_hello(const Packet& packet,
                                 const CryptoCallbacks& crypto) {
    (void)crypto;
    if (packet.type != MessageType::Hello) {
        return Result<HelloMessage>::failure(ErrorCode::MalformedMessage,
                                             "packet is not a Hello message");
    }
    const ByteView payload(packet.payload);
    if (payload.size() < kHelloFixedSize + 8) {
        return Result<HelloMessage>::failure(ErrorCode::MalformedMessage,
                                             "Hello is shorter than its fixed fields and MAC");
    }

    bool ok = false;
    const std::uint32_t raw_flags = read_be32(payload, 64, &ok);
    if (!ok) {
        return Result<HelloMessage>::failure(ErrorCode::MalformedMessage,
                                             "Hello flags are truncated");
    }
    if ((raw_flags & ~kHelloDefinedMask) != 0) {
        return Result<HelloMessage>::failure(
            ErrorCode::ReservedBitsSet,
            "Hello flags contain nonzero reserved bits", 64);
    }

    HelloFlags flags = decode_hello_flags(raw_flags);
    if (flags.hash_count > 7 || flags.cipher_count > 7 ||
        flags.auth_count > 7 || flags.key_agreement_count > 7 ||
        flags.sas_count > 7) {
        return Result<HelloMessage>::failure(
            ErrorCode::SuiteListOverflow,
            "Hello suite count exceeds the RFC limit", 64);
    }

    const std::size_t count_sum =
        static_cast<std::size_t>(flags.hash_count) + flags.cipher_count +
        flags.auth_count + flags.key_agreement_count + flags.sas_count;
    const std::size_t list_bytes = count_sum * 4;
    if (kHelloFixedSize > payload.size() - 8 ||
        list_bytes > payload.size() - 8 - kHelloFixedSize) {
        return Result<HelloMessage>::failure(
            ErrorCode::SuiteListOverflow,
            "declared Hello suite lists exceed the available message words",
            kHelloFixedSize);
    }
    if (kHelloFixedSize + list_bytes + 8 != payload.size()) {
        return Result<HelloMessage>::failure(
            ErrorCode::MalformedMessage,
            "Hello contains bytes not accounted for by the suite counts", 0);
    }

    HelloMessage message;
    message.version.assign(reinterpret_cast<const char*>(payload.data()), 4);
    message.client_id.assign(
        reinterpret_cast<const char*>(payload.data() + 4), 16);
    copy_array(payload.subview(20, 32), message.h3.data(), message.h3.size());
    copy_array(payload.subview(52, 12), message.zid.data(), message.zid.size());
    message.flags_word = raw_flags;
    message.flags = flags;

    std::size_t offset = kHelloFixedSize;
    auto hashes = parse_suite_list(payload, offset, flags.hash_count);
    if (!hashes) return Result<HelloMessage>(hashes.error());
    auto ciphers = parse_suite_list(payload, offset, flags.cipher_count);
    if (!ciphers) return Result<HelloMessage>(ciphers.error());
    auto auths = parse_suite_list(payload, offset, flags.auth_count);
    if (!auths) return Result<HelloMessage>(auths.error());
    auto keys = parse_suite_list(payload, offset, flags.key_agreement_count);
    if (!keys) return Result<HelloMessage>(keys.error());
    auto sas = parse_suite_list(payload, offset, flags.sas_count);
    if (!sas) return Result<HelloMessage>(sas.error());

    message.hash_algorithms = std::move(hashes.value());
    message.cipher_algorithms = std::move(ciphers.value());
    message.auth_tag_algorithms = std::move(auths.value());
    message.key_agreement_algorithms = std::move(keys.value());
    message.sas_algorithms = std::move(sas.value());
    copy_array(payload.subview(payload.size() - 8, 8), message.mac.data(),
               message.mac.size());
    if (!valid_mac_input(packet, 8, message.mac_input)) {
        return Result<HelloMessage>::failure(ErrorCode::MalformedMessage,
                                             "Hello MAC input is truncated");
    }
    return Result<HelloMessage>::success(std::move(message));
}

Result<CommitMessage> parse_commit(const Packet& packet,
                                   const CryptoCallbacks& crypto) {
    (void)crypto;
    if (packet.type != MessageType::Commit) {
        return Result<CommitMessage>::failure(ErrorCode::MalformedMessage,
                                              "packet is not a Commit message");
    }
    if (packet.payload.size() != kCommitPayloadSize) {
        return Result<CommitMessage>::failure(ErrorCode::MalformedMessage,
                                              "Commit must be exactly 29 words");
    }
    const ByteView payload(packet.payload);
    CommitMessage message;
    copy_array(payload.subview(0, 32), message.h2.data(), message.h2.size());
    copy_array(payload.subview(32, 12), message.zid.data(), message.zid.size());
    bool ok = false;
    message.hash_algorithm = fourcc(payload, 44, &ok);
    if (!ok) return Result<CommitMessage>::failure(ErrorCode::MalformedMessage,
                                                  "invalid selected hash algorithm", 44);
    message.cipher_algorithm = fourcc(payload, 48, &ok);
    if (!ok) return Result<CommitMessage>::failure(ErrorCode::MalformedMessage,
                                                  "invalid selected cipher algorithm", 48);
    message.auth_tag_algorithm = fourcc(payload, 52, &ok);
    if (!ok) return Result<CommitMessage>::failure(ErrorCode::MalformedMessage,
                                                  "invalid selected auth tag algorithm", 52);
    message.key_agreement_algorithm = fourcc(payload, 56, &ok);
    if (!ok) return Result<CommitMessage>::failure(ErrorCode::MalformedMessage,
                                                  "invalid selected key agreement algorithm", 56);
    message.sas_algorithm = fourcc(payload, 60, &ok);
    if (!ok) return Result<CommitMessage>::failure(ErrorCode::MalformedMessage,
                                                  "invalid selected SAS algorithm", 60);
    copy_array(payload.subview(64, 32), message.hvi.data(), message.hvi.size());
    copy_array(payload.subview(96, 8), message.mac.data(), message.mac.size());
    if (!valid_mac_input(packet, 8, message.mac_input)) {
        return Result<CommitMessage>::failure(ErrorCode::MalformedMessage,
                                              "Commit MAC input is truncated");
    }
    return Result<CommitMessage>::success(std::move(message));
}

Result<DhPartMessage> parse_dh_part(const Packet& packet,
                                    const CryptoCallbacks& crypto) {
    (void)crypto;
    if (packet.type != MessageType::DhPart1 &&
        packet.type != MessageType::DhPart2) {
        return Result<DhPartMessage>::failure(
            ErrorCode::MalformedMessage, "packet is not DHPart1 or DHPart2");
    }
    const ByteView payload(packet.payload);
    constexpr std::size_t kIdsAndMac = 4 * 8 + 8;
    if (payload.size() < 32 + 4 + kIdsAndMac) {
        return Result<DhPartMessage>::failure(
            ErrorCode::MalformedMessage,
            "DHPart is too short for H1, a public value, IDs and MAC");
    }
    const std::size_t public_value_size = payload.size() - 32 - kIdsAndMac;
    if (public_value_size < 4 || (public_value_size & 3u) != 0) {
        return Result<DhPartMessage>::failure(
            ErrorCode::MalformedMessage,
            "DH public value length is not a nonempty multiple of four", 32);
    }

    DhPartMessage message;
    copy_array(payload.subview(0, 32), message.h1.data(), message.h1.size());
    message.public_value.assign(
        payload.begin() + 32,
        payload.begin() + static_cast<std::ptrdiff_t>(32 + public_value_size));
    if (std::all_of(message.public_value.begin(), message.public_value.end(),
                    [](std::uint8_t value) { return value == 0; })) {
        return Result<DhPartMessage>::failure(
            ErrorCode::InvalidAlgorithm,
            "DH public value must not be the all-zero group element", 32);
    }
    const std::size_t id_offset = 32 + public_value_size;
    copy_array(payload.subview(id_offset, 8), message.rs1_id.data(),
               message.rs1_id.size());
    copy_array(payload.subview(id_offset + 8, 8), message.rs2_id.data(),
               message.rs2_id.size());
    copy_array(payload.subview(id_offset + 16, 8), message.aux_secret_id.data(),
               message.aux_secret_id.size());
    copy_array(payload.subview(id_offset + 24, 8), message.pbx_secret_id.data(),
               message.pbx_secret_id.size());
    copy_array(payload.subview(payload.size() - 8, 8), message.mac.data(),
               message.mac.size());
    if (!valid_mac_input(packet, 8, message.mac_input)) {
        return Result<DhPartMessage>::failure(ErrorCode::MalformedMessage,
                                              "DHPart MAC input is truncated");
    }
    return Result<DhPartMessage>::success(std::move(message));
}

Result<ConfirmMessage> parse_confirm(const Packet& packet,
                                     const CryptoCallbacks& crypto) {
    (void)crypto;
    if (packet.type != MessageType::Confirm1 &&
        packet.type != MessageType::Confirm2) {
        return Result<ConfirmMessage>::failure(
            ErrorCode::MalformedMessage, "packet is not Confirm1 or Confirm2");
    }
    const ByteView payload(packet.payload);
    ConfirmMessage message;

    if (payload.size() == 48 || payload.size() == 44) {
        message.format = ConfirmFormat::PlainVerification;
        message.has_hash_image = true;
        copy_array(payload.subview(0, 32), message.h0.data(), message.h0.size());
        const bool has_expiry = payload.size() == 48;
        const std::size_t expiry_offset = 32;
        const std::size_t mac_offset = has_expiry ? 40 : 36;
        bool ok = false;
        message.flags_word = read_be32(payload, expiry_offset, &ok);
        if (!ok || (message.flags_word & ~0xFFu) != 0) {
            return Result<ConfirmMessage>::failure(
                ErrorCode::ReservedBitsSet,
                "Confirm flags contain nonzero reserved bits", expiry_offset);
        }
        if (has_expiry) {
            message.cache_expiry = read_be32(payload, 36, &ok);
            if (!ok) {
                return Result<ConfirmMessage>::failure(
                    ErrorCode::MalformedMessage, "Confirm cache expiry is truncated");
            }
        }
        copy_array(payload.subview(mac_offset, 8), message.mac.data(),
                   message.mac.size());
        if (!valid_mac_input(packet, 8, message.mac_input)) {
            return Result<ConfirmMessage>::failure(
                ErrorCode::MalformedMessage, "Confirm MAC input is truncated");
        }
        return Result<ConfirmMessage>::success(std::move(message));
    }

    if (payload.size() >= 64) {
        message.format = ConfirmFormat::RfcEncrypted;
        message.has_hash_image = false;
        copy_array(payload.subview(0, 8), message.mac.data(), message.mac.size());
        copy_array(payload.subview(8, 16), message.cfb_iv.data(),
                   message.cfb_iv.size());
        message.encrypted_body.assign(payload.begin() + 24, payload.end());
        // RFC 6189 MACs the encrypted body with mackey, not H0.
        message.mac_input = message.encrypted_body;
        return Result<ConfirmMessage>::success(std::move(message));
    }

    return Result<ConfirmMessage>::failure(
        ErrorCode::MalformedMessage,
        "Confirm body is neither the 19-word RFC form nor the verification form");
}

bool algorithm_offered(const std::vector<std::string>& offered,
                       const std::string& selected) {
    return std::find(offered.begin(), offered.end(), selected) != offered.end();
}

bool is_sha256(const std::string& algorithm) {
    return algorithm == "S256";
}

bool is_diffie_hellman(const std::string& algorithm) {
    return algorithm == "DH2k" || algorithm == "DH3k" ||
           algorithm == "DH4k" || algorithm == "EC25" ||
           algorithm == "EC38" || algorithm == "EC52";
}

Bytes build_hello_payload(const HelloMessage& hello) {
    if (hello.version.size() > 4 || hello.client_id.size() > 16 ||
        hello.hash_algorithms.size() > 7 ||
        hello.cipher_algorithms.size() > 7 ||
        hello.auth_tag_algorithms.size() > 7 ||
        hello.key_agreement_algorithms.size() > 7 ||
        hello.sas_algorithms.size() > 7) {
        return {};
    }
    const auto valid_algorithm = [](const std::string& value) {
        return value.size() <= 4;
    };
    if (!std::all_of(hello.hash_algorithms.begin(),
                     hello.hash_algorithms.end(), valid_algorithm) ||
        !std::all_of(hello.cipher_algorithms.begin(),
                     hello.cipher_algorithms.end(), valid_algorithm) ||
        !std::all_of(hello.auth_tag_algorithms.begin(),
                     hello.auth_tag_algorithms.end(), valid_algorithm) ||
        !std::all_of(hello.key_agreement_algorithms.begin(),
                     hello.key_agreement_algorithms.end(), valid_algorithm) ||
        !std::all_of(hello.sas_algorithms.begin(),
                     hello.sas_algorithms.end(), valid_algorithm)) {
        return {};
    }
    Bytes payload;
    Bytes version = Bytes(hello.version.begin(), hello.version.end());
    version.resize(4, 0x20u);
    append_bytes(payload, version);
    Bytes client_id = Bytes(hello.client_id.begin(), hello.client_id.end());
    client_id.resize(16, 0);
    append_bytes(payload, client_id);
    append_bytes(payload, hello.h3);
    append_bytes(payload, hello.zid);

    HelloFlags counts = hello.flags;
    counts.hash_count = static_cast<std::uint8_t>(hello.hash_algorithms.size());
    counts.cipher_count = static_cast<std::uint8_t>(hello.cipher_algorithms.size());
    counts.auth_count =
        static_cast<std::uint8_t>(hello.auth_tag_algorithms.size());
    counts.key_agreement_count =
        static_cast<std::uint8_t>(hello.key_agreement_algorithms.size());
    counts.sas_count = static_cast<std::uint8_t>(hello.sas_algorithms.size());
    const auto flags = encode_hello_flags(counts);
    if (!flags) {
        return {};
    }
    append_be32(payload, flags.value());

    auto append_algorithms = [&payload](const std::vector<std::string>& list) {
        for (std::size_t i = 0; i < list.size(); ++i) {
            Bytes entry = Bytes(list[i].begin(), list[i].end());
            entry.resize(4, 0x20u);
            append_bytes(payload, entry);
        }
    };
    append_algorithms(hello.hash_algorithms);
    append_algorithms(hello.cipher_algorithms);
    append_algorithms(hello.auth_tag_algorithms);
    append_algorithms(hello.key_agreement_algorithms);
    append_algorithms(hello.sas_algorithms);
    append_bytes(payload, hello.mac);
    return payload;
}

Bytes build_commit_payload(const CommitMessage& commit) {
    if (commit.hash_algorithm.size() > 4 ||
        commit.cipher_algorithm.size() > 4 ||
        commit.auth_tag_algorithm.size() > 4 ||
        commit.key_agreement_algorithm.size() > 4 ||
        commit.sas_algorithm.size() > 4) {
        return {};
    }
    Bytes payload;
    append_bytes(payload, commit.h2);
    append_bytes(payload, commit.zid);
    auto append_algorithm = [&payload](const std::string& value) {
        Bytes entry = Bytes(value.begin(), value.end());
        entry.resize(4, 0x20u);
        append_bytes(payload, entry);
    };
    append_algorithm(commit.hash_algorithm);
    append_algorithm(commit.cipher_algorithm);
    append_algorithm(commit.auth_tag_algorithm);
    append_algorithm(commit.key_agreement_algorithm);
    append_algorithm(commit.sas_algorithm);
    append_bytes(payload, commit.hvi);
    append_bytes(payload, commit.mac);
    return payload;
}

Bytes build_dh_part_payload(const DhPartMessage& dhpart) {
    Bytes payload;
    append_bytes(payload, dhpart.h1);
    append_bytes(payload, dhpart.public_value);
    append_bytes(payload, dhpart.rs1_id);
    append_bytes(payload, dhpart.rs2_id);
    append_bytes(payload, dhpart.aux_secret_id);
    append_bytes(payload, dhpart.pbx_secret_id);
    append_bytes(payload, dhpart.mac);
    return payload;
}

Bytes build_confirm_payload(const ConfirmMessage& confirm) {
    Bytes payload;
    if (confirm.format == ConfirmFormat::RfcEncrypted) {
        append_bytes(payload, confirm.mac);
        append_bytes(payload, confirm.cfb_iv);
        append_bytes(payload, confirm.encrypted_body);
        return payload;
    }
    append_bytes(payload, confirm.h0);
    append_be32(payload, confirm.flags_word & 0xFFu);
    append_be32(payload, confirm.cache_expiry);
    append_bytes(payload, confirm.mac);
    return payload;
}

}  // namespace zrtp
