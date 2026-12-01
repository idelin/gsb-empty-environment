#ifndef COSE_ENCRYPT0_H
#define COSE_ENCRYPT0_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace cose {

enum class ErrorCode : std::uint8_t {
    ok = 0,
    malformed_cbor,
    non_canonical_cbor,
    trailing_data,
    invalid_tag,
    invalid_structure,
    protected_header_not_map,
    header_not_map,
    duplicate_header,
    algorithm_missing,
    algorithm_unprotected,
    algorithm_not_allowed,
    critical_in_unprotected,
    critical_invalid,
    critical_unknown,
    critical_not_present,
    header_type_invalid,
    iv_missing,
    iv_invalid_length,
    nonce_reused,
    nonce_limit_reached,
    callback_missing,
    aead_failed,
    internal_error
};

const char* error_code_name(ErrorCode code) noexcept;

struct ByteView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;

    constexpr ByteView() noexcept = default;
    constexpr ByteView(const std::uint8_t* bytes, std::size_t length) noexcept
        : data(bytes), size(length) {}
    explicit ByteView(const std::vector<std::uint8_t>& bytes) noexcept
        : data(bytes.data()), size(bytes.size()) {}
    template <std::size_t N>
    constexpr ByteView(const std::array<std::uint8_t, N>& bytes) noexcept
        : data(bytes.data()), size(N) {}

    constexpr bool empty() const noexcept { return size == 0; }
};

enum class Algorithm : std::int64_t {
    a256gcm = 3,
    chacha20_poly1305 = 24
};

struct AeadDecryptRequest {
    Algorithm algorithm;
    ByteView key_id;
    ByteView nonce;
    ByteView aad;
    ByteView ciphertext;
};

using AeadDecryptCallback = bool (*)(
    void* context,
    const AeadDecryptRequest& request,
    std::vector<std::uint8_t>& plaintext,
    std::string& error_message);

enum class NonceObservation : std::uint8_t {
    accepted = 0,
    duplicate,
    limit_reached
};

class NonceReuseGuard {
public:
    static constexpr std::uint64_t default_max_nonces_per_key =
        (std::uint64_t{1} << 32) - 1;

    explicit NonceReuseGuard(
        std::uint64_t max_nonces_per_key = default_max_nonces_per_key);

    NonceObservation observe(
        ByteView key_id,
        Algorithm algorithm,
        const std::array<std::uint8_t, 12>& nonce);

    std::size_t observed_count(ByteView key_id, Algorithm algorithm) const;
    void clear();

private:
    struct KeyIdentity {
        std::string key_id;
        Algorithm algorithm;

        bool operator<(const KeyIdentity& other) const noexcept;
    };

    struct KeyState {
        std::set<std::array<std::uint8_t, 12>> nonces;
        std::uint64_t count = 0;
    };

    std::uint64_t max_nonces_per_key_;
    mutable std::mutex mutex_;
    std::map<KeyIdentity, KeyState> states_;
};

struct VerifyOptions {
    std::uint32_t max_cbor_depth = 32;
    std::uint64_t max_nonces_per_key =
        NonceReuseGuard::default_max_nonces_per_key;
};

struct VerifyResult {
    ErrorCode code = ErrorCode::ok;
    std::string message;
    std::vector<std::uint8_t> plaintext;

    bool ok() const noexcept { return code == ErrorCode::ok; }
};

class Encrypt0Verifier {
public:
    Encrypt0Verifier();
    explicit Encrypt0Verifier(VerifyOptions options);

    VerifyResult verify_and_decrypt(
        ByteView cose_message,
        ByteView external_aad,
        AeadDecryptCallback callback,
        void* callback_context = nullptr);

    NonceReuseGuard& nonce_guard() noexcept;
    const NonceReuseGuard& nonce_guard() const noexcept;
    void reset_nonce_history();

private:
    VerifyOptions options_;
    NonceReuseGuard nonce_guard_;
};

}  // namespace cose

#endif  // COSE_ENCRYPT0_H
