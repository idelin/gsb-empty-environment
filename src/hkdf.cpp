#include "ldacs/hkdf.hpp"

#include <algorithm>
#include <cstring>

#include "ldacs/hmac_sha256.hpp"
#include "ldacs/sha256.hpp"

namespace ldacs {

namespace {

constexpr const char* kMakeSaltLabel = "LDACS-AUTH/MAKE/HKDF-Salt/v1";

Bytes protocolSalt() {
    std::array<uint8_t, 32> digest = Sha256::hash32(
        reinterpret_cast<const uint8_t*>(kMakeSaltLabel),
        std::char_traits<char>::length(kMakeSaltLabel));
    return Bytes(digest.begin(), digest.end());
}

} // namespace

Key32 hkdfSha256Extract(const Bytes& salt, const Bytes& inputKeyMaterial) {
    const Bytes& effectiveSalt = salt.empty() ? protocolSalt() : salt;
    Key32 prk{};
    hmacSha256(effectiveSalt.data(), effectiveSalt.size(),
               inputKeyMaterial.empty() ? nullptr : inputKeyMaterial.data(),
               inputKeyMaterial.size(), prk.data());
    return prk;
}

Bytes hkdfSha256Expand(const Key32& prk, const Bytes& info, size_t outputLength) {
    Bytes output;
    output.resize(outputLength);

    Bytes previous;
    size_t generated = 0;
    uint8_t counter = 1;

    while (generated < outputLength) {
        Bytes blockInput;
        blockInput.reserve(previous.size() + info.size() + 1);
        blockInput.insert(blockInput.end(), previous.begin(), previous.end());
        blockInput.insert(blockInput.end(), info.begin(), info.end());
        blockInput.push_back(counter);

        MacTag block{};
        hmacSha256(prk, blockInput, block);

        size_t copyLength = std::min(HMAC_TAG_SIZE, outputLength - generated);
        std::memcpy(output.data() + generated, block.data(), copyLength);
        generated += copyLength;
        previous.assign(block.begin(), block.end());
        ++counter;
    }
    return output;
}

Bytes hkdfSha256(const Key32& makeRoot, const Bytes& info, size_t outputLength) {
    Key32 prk = hkdfSha256Extract(protocolSalt(), Bytes(makeRoot.begin(), makeRoot.end()));
    return hkdfSha256Expand(prk, info, outputLength);
}

} // namespace ldacs
