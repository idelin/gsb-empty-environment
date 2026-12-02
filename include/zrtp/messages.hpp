#ifndef ZRTP_MESSAGES_HPP
#define ZRTP_MESSAGES_HPP

#include <cstdint>
#include <string>
#include <vector>

#include "bytes.hpp"
#include "crypto.hpp"
#include "error.hpp"
#include "wire.hpp"

namespace zrtp {

constexpr std::uint32_t kHelloFlagPassive = 1u << 28;
constexpr std::uint32_t kHelloFlagMitm = 1u << 29;
constexpr std::uint32_t kHelloFlagSas = 1u << 30;

struct HelloFlags {
    bool passive = false;
    bool mitm = false;
    bool sas = false;
    std::uint8_t hash_count = 0;
    std::uint8_t cipher_count = 0;
    std::uint8_t auth_count = 0;
    std::uint8_t key_agreement_count = 0;
    std::uint8_t sas_count = 0;
};

HelloFlags decode_hello_flags(std::uint32_t word);
Result<std::uint32_t> encode_hello_flags(const HelloFlags& flags);

struct HelloMessage {
    std::string version;
    std::string client_id;
    Digest h3;
    Zid zid{};
    std::uint32_t flags_word = 0;
    HelloFlags flags{};
    std::vector<std::string> hash_algorithms;
    std::vector<std::string> cipher_algorithms;
    std::vector<std::string> auth_tag_algorithms;
    std::vector<std::string> key_agreement_algorithms;
    std::vector<std::string> sas_algorithms;
    Mac mac{};
    Bytes mac_input;
};

struct CommitMessage {
    Digest h2;
    Zid zid{};
    std::string hash_algorithm;
    std::string cipher_algorithm;
    std::string auth_tag_algorithm;
    std::string key_agreement_algorithm;
    std::string sas_algorithm;
    Digest hvi;
    Mac mac{};
    Bytes mac_input;
};

struct DhPartMessage {
    Digest h1;
    Bytes public_value;
    Mac rs1_id{};
    Mac rs2_id{};
    Mac aux_secret_id{};
    Mac pbx_secret_id{};
    Mac mac{};
    Bytes mac_input;
};

enum class ConfirmFormat {
    PlainVerification,
    RfcEncrypted
};

struct ConfirmMessage {
    ConfirmFormat format = ConfirmFormat::PlainVerification;
    bool has_hash_image = false;
    Digest h0;
    std::uint32_t flags_word = 0;
    std::uint32_t cache_expiry = 0;
    Mac mac{};
    Bytes mac_input;

    // Present when format == RfcEncrypted. HandshakeVerifier decrypts this
    // with zrtpkeyr/zrtpkeyi when s0 or DHResult is available. Callers may
    // also recover H0/flags themselves and use ingest_confirm().
    std::array<std::uint8_t, 16> cfb_iv{};
    Bytes encrypted_body;
};

Result<HelloMessage> parse_hello(const Packet& packet,
                                 const CryptoCallbacks& crypto);
Result<CommitMessage> parse_commit(const Packet& packet,
                                   const CryptoCallbacks& crypto);
Result<DhPartMessage> parse_dh_part(const Packet& packet,
                                    const CryptoCallbacks& crypto);
Result<ConfirmMessage> parse_confirm(const Packet& packet,
                                     const CryptoCallbacks& crypto);

bool algorithm_offered(const std::vector<std::string>& offered,
                       const std::string& selected);

bool is_sha256(const std::string& algorithm);
bool is_diffie_hellman(const std::string& algorithm);

Bytes build_hello_payload(const HelloMessage& hello);
Bytes build_commit_payload(const CommitMessage& commit);
Bytes build_dh_part_payload(const DhPartMessage& dhpart);
Bytes build_confirm_payload(const ConfirmMessage& confirm);

}  // namespace zrtp

#endif  // ZRTP_MESSAGES_HPP
