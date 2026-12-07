#pragma once

#include "eap_ikev2/common.hpp"
#include "eap_ikev2/crypto.hpp"

#include <cstdint>
#include <optional>

namespace eap_ikev2 {

constexpr std::uint8_t EAP_CODE_REQUEST = 1;
constexpr std::uint8_t EAP_CODE_RESPONSE = 2;
constexpr std::uint8_t EAP_CODE_SUCCESS = 3;
constexpr std::uint8_t EAP_CODE_FAILURE = 4;
constexpr std::uint8_t EAP_TYPE_IKEV2 = 49;

constexpr std::uint8_t EAP_IKEV2_FLAG_LENGTH_INCLUDED = 0x80;
constexpr std::uint8_t EAP_IKEV2_FLAG_MORE_FRAGMENTS = 0x40;
constexpr std::uint8_t EAP_IKEV2_FLAG_ICV_INCLUDED = 0x20;

struct ParsedEapFrame {
    std::uint8_t code = 0;
    std::uint8_t identifier = 0;
    std::uint8_t type = 0;
    std::uint8_t flags = 0;
    std::uint16_t eapLength = 0;
    bool hasMessageLength = false;
    std::uint32_t messageLength = 0;
    std::size_t chunkOffset = 0;
    std::size_t chunkSize = 0;
    std::size_t icvOffset = static_cast<std::size_t>(-1);
    Bytes chunk;
    Bytes icv;
    bool fragmentAck = false;
};

ParsedEapFrame parseEapMethodFrame(const Bytes& packet,
                                   std::size_t integrityTagLength = IKE_INTEGRITY_TAG_LENGTH);

struct EapResultFrame {
    std::uint8_t code;
    std::uint8_t identifier;
};

EapResultFrame parseEapResultFrame(const Bytes& packet);
Bytes encodeEapResultFrame(std::uint8_t code, std::uint8_t identifier);

Bytes encodeEapMethodFrame(std::uint8_t code, std::uint8_t identifier, std::uint8_t flags,
                           const Bytes& chunk,
                           const std::optional<std::uint32_t>& totalMessageLength = std::nullopt,
                           const Bytes& icv = {});

Bytes encodeFragmentAck(std::uint8_t code, std::uint8_t identifier);

class FragmentReassembler {
public:
    void reset();
    bool active() const noexcept { return active_; }
    std::uint32_t expectedLength() const noexcept { return totalLength_; }
    std::size_t assembledSize() const noexcept { return assembled_.size(); }

    Bytes accept(const ParsedEapFrame& frame, std::uint32_t maximumTotalLength,
                 std::uint32_t maximumFragmentCount);

private:
    bool active_ = false;
    std::uint32_t totalLength_ = 0;
    std::uint32_t fragmentCount_ = 0;
    Bytes assembled_;
};

class EapFragmentSender {
public:
    EapFragmentSender(Bytes message, std::size_t chunkBytes);

    bool finished() const noexcept { return offset_ >= message_.size(); }
    std::size_t totalSize() const noexcept { return message_.size(); }
    std::size_t offset() const noexcept { return offset_; }

    struct Fragment {
        Bytes packet;
        bool moreFragments;
        bool first;
    };

    Fragment buildNext(std::uint8_t code, std::uint8_t identifier, const Bytes* integrityKey);

private:
    Bytes message_;
    std::size_t chunkBytes_;
    std::size_t offset_ = 0;
};

} // namespace eap_ikev2
