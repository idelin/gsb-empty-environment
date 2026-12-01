#include "smb311/preauth.hpp"

#include <cstdint>

namespace smb311 {

PreauthIntegrity::PreauthIntegrity() noexcept : digest_{} {}

void PreauthIntegrity::reset() noexcept {
    digest_.fill(0);
}

void PreauthIntegrity::update(ByteSpan smb2_message) {
    Sha512 hasher;
    hasher.update(ByteSpan(digest_.data(), digest_.size()));
    hasher.update(smb2_message);
    digest_ = hasher.finalize();
}

Validation PreauthIntegrity::verify(ByteSpan expected) const noexcept {
    if (expected.size != digest_.size()) {
        return make_error(ErrorCode::truncated, expected.size,
                          "expected preauth digest must be 64 bytes");
    }
    std::uint8_t difference = 0;
    for (std::size_t index = 0; index < digest_.size(); ++index) {
        difference = static_cast<std::uint8_t>(
            difference | static_cast<std::uint8_t>(digest_[index] ^
                                                   expected.data[index]));
    }
    if (difference != 0U) {
        return make_error(ErrorCode::invalid_context, 0,
                          "preauth integrity hash mismatch");
    }
    return success();
}

PreauthIntegrity::Digest PreauthIntegrity::compute(
    const std::vector<ByteSpan>& messages) {
    PreauthIntegrity tracker;
    for (const ByteSpan message : messages) {
        tracker.update(message);
    }
    return tracker.digest();
}

}  // namespace smb311
