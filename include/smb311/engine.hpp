#ifndef SMB311_ENGINE_HPP
#define SMB311_ENGINE_HPP

#include "smb311/bytes.hpp"
#include "smb311/frame.hpp"
#include "smb311/negotiate.hpp"
#include "smb311/preauth.hpp"
#include "smb311/transform.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <vector>

namespace smb311 {

enum class Direction {
    client_to_server,
    server_to_client
};

enum class HandshakeState {
    start,
    negotiate_seen,
    negotiated,
    session_setup,
    established
};

struct TransformCryptoContext {
    std::uint16_t cipher;
    TransformHeader header;
    ByteSpan header_bytes;
    ByteSpan ciphertext;
};

using DecryptCallback = std::function<Validation(
    const TransformCryptoContext& context,
    std::vector<std::uint8_t>& plaintext)>;

struct GuardPolicy {
    NegotiatePolicy negotiate;
    FrameParseOptions frames;
    TransformParseOptions transform;
    std::size_t max_nonces_per_session = 1048576U;
    std::size_t max_sessions = 4096U;
    bool require_mandatory_encryption = true;
    bool require_decrypt_callback = true;
    bool enforce_handshake_order = true;
    bool reject_plaintext_compression = true;
};

struct ProcessedFrame {
    WireFrameKind kind;
    bool authenticated;
    bool plaintext_inspected;
    std::vector<std::uint8_t> plaintext;
};

class Smb311Guard {
public:
    explicit Smb311Guard(GuardPolicy policy = GuardPolicy{});

    void set_decrypt_callback(DecryptCallback callback);

    Result<ProcessedFrame> process(ByteSpan netbios_frame, Direction direction);

    Validation enforce_encryption(std::uint64_t session_id, std::uint16_t cipher);
    void close_session(std::uint64_t session_id);
    void reset();

    const PreauthIntegrity& preauth() const noexcept { return preauth_; }
    PreauthIntegrity::Digest preauth_digest() const noexcept {
        return preauth_.digest();
    }

    HandshakeState handshake_state() const noexcept { return state_; }
    std::optional<std::uint16_t> negotiated_cipher() const noexcept {
        return negotiated_cipher_;
    }
    bool encryption_required(std::uint64_t session_id) const;
    std::size_t nonce_count(std::uint64_t session_id) const {
        return nonce_registry_.count(session_id);
    }

private:
    struct SessionBinding {
        std::uint16_t cipher;
        bool encryption_required;
    };

    Validation check_plaintext_bindings(const Smb2Frame& frame,
                                        Direction direction) const;
    Validation validate_direction(const Smb2Header& header,
                                  Direction direction) const;
    Result<ProcessedFrame> process_plaintext(ByteSpan smb2_message,
                                             const Smb2Frame& frame,
                                             Direction direction);
    Result<ProcessedFrame> process_encrypted(ByteSpan wire_payload,
                                             Direction direction);
    Result<ProcessedFrame> inspect_plaintext(const std::vector<std::uint8_t>& bytes,
                                             std::uint64_t expected_session_id,
                                             bool authenticated,
                                             Direction direction);

    GuardPolicy policy_;
    DecryptCallback decrypt_callback_;
    PreauthIntegrity preauth_;
    NonceRegistry nonce_registry_;
    std::map<std::uint64_t, SessionBinding> sessions_;
    std::vector<std::uint16_t> offered_ciphers_;
    std::optional<std::uint16_t> negotiated_cipher_;
    HandshakeState state_;
    bool negotiate_request_seen_;
};

}  // namespace smb311

#endif
