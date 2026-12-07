#pragma once

#include "eap_pax/crypto.hpp"

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace eap_pax {

constexpr std::uint8_t kEapRequest = 1;
constexpr std::uint8_t kEapResponse = 2;
constexpr std::uint8_t kEapPaxType = 46;
constexpr std::size_t kNonceLength = 32;
constexpr std::size_t kMacLength = 16;
constexpr std::size_t kFixedHeaderLength = 10;
constexpr std::size_t kIcvLength = 16;
constexpr std::uint8_t kMacHmacSha256_128 = 0x02;

enum class OpCode : std::uint8_t {
    Std1 = 0x01,
    Std2 = 0x02,
    Std3 = 0x03,
    Std4 = 0x04,
    Ack = 0x21
};

enum class Flag : std::uint8_t {
    MoreFragments = 0x01,
    CiphertextEnabled = 0x02,
    AdeIncluded = 0x04,
    ReservedMask = 0xf8
};

enum class Role {
    Client,
    Server
};

enum class State {
    Idle,
    WaitStd2,
    WaitStd3,
    WaitStd4,
    Complete,
    Failed
};

enum class ErrorCode {
    MalformedFrame,
    InvalidLength,
    UnsupportedType,
    UnsupportedOp,
    IllegalTransition,
    SessionMismatch,
    UnsupportedMacId,
    UnsupportedDhGroup,
    UnsupportedPublicKey,
    UnsupportedFlags,
    InconsistentCe,
    UnexpectedAde,
    MissingAde,
    InvalidAde,
    DecryptionFailed,
    InvalidA,
    InvalidB,
    InvalidCid,
    InvalidMacCk,
    InvalidIcv,
    SessionFailed,
    CryptoFailure
};

class PaxError : public std::runtime_error {
public:
    PaxError(ErrorCode code, const std::string& message);

    ErrorCode code() const noexcept;

private:
    ErrorCode code_;
};

std::string error_message(ErrorCode code);

struct AdeElement {
    std::uint8_t type = 0;
    Bytes value;
};

struct Frame {
    std::uint8_t code = 0;
    std::uint8_t identifier = 0;
    std::uint8_t op = 0;
    std::uint8_t flags = 0;
    std::uint8_t mac_id = 0;
    std::uint8_t dh_group_id = 0;
    std::uint8_t public_key_id = 0;
    Bytes a;
    Bytes b;
    Bytes cid;
    Bytes mac_ck;
    Bytes ade_raw;
    Bytes raw;
};

struct KeySchedule {
    Bytes authentication_key_next;
    Bytes mak;
    Bytes mk;
    Bytes ck;
    Bytes ick;
    Bytes mid;
    Bytes msk;
    Bytes emsk;
    Bytes iv;
};

struct Config {
    Role role = Role::Server;
    Bytes password;
    Bytes cid;
    std::uint8_t first_identifier = 1;
    bool accept_legacy_ack = true;
    bool emit_legacy_ack = false;
    Bytes fixed_nonce;
};

Bytes derive_authentication_key(const Bytes& password);
KeySchedule derive_key_schedule(const Bytes& authentication_key,
                                const Bytes& a,
                                const Bytes& b);
Bytes pax_kdf_16(const Bytes& key, const std::string& label, const Bytes& entropy);
Bytes pax_kdf_64(const Bytes& key, const std::string& label, const Bytes& entropy);

Frame parse_frame(const Bytes& raw);
Bytes encode_frame(const Frame& frame, const Bytes& icv_key);
void verify_icv(const Bytes& raw, const Bytes& icv_key);

Bytes encode_ade(const std::vector<AdeElement>& elements);
std::vector<AdeElement> decode_ade(const Bytes& plaintext);
Bytes encrypt_ade(const KeySchedule& keys,
                  OpCode op,
                  const std::vector<AdeElement>& elements,
                  const Bytes& entropy);
std::vector<AdeElement> decrypt_ade(const KeySchedule& keys,
                                    OpCode op,
                                    const Bytes& ciphertext,
                                    const Bytes& entropy);

class PaxEndpoint {
public:
    explicit PaxEndpoint(Config config);

    Role role() const noexcept;
    State state() const noexcept;
    bool complete() const noexcept;
    std::uint8_t identifier() const noexcept;
    const KeySchedule& keys() const;
    const Frame& last_frame() const;
    const std::vector<AdeElement>& last_ade() const;

    void set_ade(OpCode op, std::vector<AdeElement> elements, bool encrypted = false);
    Bytes start(std::uint8_t identifier = 1);
    std::optional<Bytes> feed(const Bytes& raw);

private:
    struct PendingAde {
        std::vector<AdeElement> elements;
        bool encrypted = false;
    };

    Config config_;
    State state_ = State::Idle;
    Bytes authentication_key_;
    Bytes nonce_;
    Bytes peer_nonce_;
    KeySchedule keys_;
    bool has_keys_ = false;
    Frame last_frame_;
    std::vector<AdeElement> last_ade_;
    std::uint8_t identifier_ = 0;
    std::uint8_t expected_identifier_ = 0;
    std::optional<PendingAde> std2_ade_;
    std::optional<PendingAde> std3_ade_;
    std::optional<PendingAde> std4_ade_;

    Bytes generate_nonce() const;
    Bytes make_std1(std::uint8_t identifier);
    std::optional<Bytes> handle_std1(Frame frame);
    std::optional<Bytes> handle_std2(Frame frame);
    std::optional<Bytes> handle_std3(Frame frame);
    std::optional<Bytes> handle_std4(Frame frame);
    Bytes make_std2(std::uint8_t identifier);
    Bytes make_std3(std::uint8_t identifier);
    Bytes make_std4(std::uint8_t identifier);
    Bytes session_entropy() const;
    std::vector<AdeElement> handle_ade(const Frame& frame, OpCode op);
    PendingAde pending_ade(OpCode op) const;
    void validate_suite(const Frame& frame) const;
    void validate_flags(const Frame& frame) const;
    void validate_expected_op(const Frame& frame, OpCode expected) const;
    void validate_expected_code(const Frame& frame, std::uint8_t expected) const;
    void mark_failed();
};

} // namespace eap_pax
