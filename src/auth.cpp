#include "zrtp/auth.hpp"

#include <exception>

namespace zrtp {

Result<Digest> hash_sha256(const CryptoCallbacks& crypto, ByteView data) {
    if (!crypto.sha256) {
        return Result<Digest>::failure(ErrorCode::CryptoFailure,
                                       "SHA-256 callback is not installed");
    }
    try {
        return Result<Digest>::success(crypto.sha256(data));
    } catch (const std::exception& error) {
        return Result<Digest>::failure(
            ErrorCode::CryptoFailure,
            std::string("SHA-256 callback threw: ") + error.what());
    } catch (...) {
        return Result<Digest>::failure(ErrorCode::CryptoFailure,
                                       "SHA-256 callback threw an unknown exception");
    }
}

Result<Mac> compute_mac8(const CryptoCallbacks& crypto, ByteView key,
                        ByteView covered) {
    if (!crypto.hmac_sha256) {
        return Result<Mac>::failure(ErrorCode::CryptoFailure,
                                    "HMAC-SHA256 callback is not installed");
    }
    try {
        return Result<Mac>::success(mac8(crypto.hmac_sha256(key, covered)));
    } catch (const std::exception& error) {
        return Result<Mac>::failure(
            ErrorCode::CryptoFailure,
            std::string("HMAC-SHA256 callback threw: ") + error.what());
    } catch (...) {
        return Result<Mac>::failure(
            ErrorCode::CryptoFailure,
            "HMAC-SHA256 callback threw an unknown exception");
    }
}

Status verify_mac8(const CryptoCallbacks& crypto, ByteView key,
                  ByteView covered, const Mac& expected) {
    const auto actual = compute_mac8(crypto, key, covered);
    if (!actual) {
        return Status(actual.error());
    }
    if (!constant_time_equal(actual.value(), expected)) {
        return Status::failure(ErrorCode::MacMismatch,
                               "truncated HMAC-SHA256 authentication failed");
    }
    return Status::success();
}

Status verify_hash_image(const CryptoCallbacks& crypto, const Digest& preimage,
                         const Digest& commitment) {
    const auto actual = hash_sha256(crypto, preimage);
    if (!actual) {
        return Status(actual.error());
    }
    if (!constant_time_equal(actual.value(), commitment)) {
        return Status::failure(
            ErrorCode::HashChainMismatch,
            "hash preimage does not match the previously committed image");
    }
    return Status::success();
}

}  // namespace zrtp
