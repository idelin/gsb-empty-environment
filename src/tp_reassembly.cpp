#include "someipsec/tp_reassembly.hpp"

#include <limits>

#include "someipsec/codec.hpp"

namespace someipsec {
namespace {

constexpr std::uint32_t kTpOffsetMask = 0xFFFFFFF0U;
constexpr std::uint32_t kTpReservedMask = 0x0000000EU;
constexpr std::uint32_t kTpMoreFlag = 0x00000001U;
constexpr std::uint32_t kTpAlignment = 16U;

}  // namespace

Result<TpHeader> parseTpHeader(const Byte* data, std::size_t size) {
    if (data == nullptr || size < 4U) {
        return SecError::Truncated;
    }

    const std::uint32_t raw = readU32(data);
    TpHeader header{};
    header.offset = raw & kTpOffsetMask;
    header.reserved = static_cast<std::uint8_t>((raw & kTpReservedMask) >> 1U);
    header.moreSegments = (raw & kTpMoreFlag) != 0U;

    if ((header.offset % kTpAlignment) != 0U) {
        return SecError::TpOffsetUnaligned;
    }
    if ((raw & kTpReservedMask) != 0U) {
        return SecError::BadTpHeader;
    }
    return header;
}

TpStreamKey makeStreamKey(const SomeIpHeader& header) noexcept {
    return TpStreamKey{header.serviceId, header.methodId, header.clientId,
                       header.sessionId};
}

TpReassembler::TpReassembler(TpLimits limits) noexcept
    : limits_(limits),
      fragmentCount_(0),
      finalOffset_(std::numeric_limits<std::uint32_t>::max()),
      completed_(false) {}

Result<std::vector<Byte>> TpReassembler::addSegment(
    const TpHeader& tpHeader, const Byte* payload, std::size_t payloadSize) {
    if (completed_) {
        return SecError::TpAfterLast;
    }
    if (payload == nullptr || payloadSize == 0U) {
        return SecError::TpEmptySegment;
    }

    if ((tpHeader.offset % kTpAlignment) != 0U) {
        return SecError::TpOffsetUnaligned;
    }

    if (fragmentCount_ >= limits_.maxFragments) {
        return SecError::TpBudgetExceeded;
    }

    const std::uint64_t start64 = static_cast<std::uint64_t>(tpHeader.offset);
    const std::uint64_t end64 = start64 + static_cast<std::uint64_t>(payloadSize);
    if (end64 > std::numeric_limits<std::uint32_t>::max()) {
        return SecError::TpOverflow;
    }

    const auto start = static_cast<std::uint32_t>(start64);
    const auto end = static_cast<std::uint32_t>(end64);

    if (fragmentCount_ == 0U && start != 0U) {
        return SecError::TpBadFirstOffset;
    }

    if (end64 > static_cast<std::uint64_t>(limits_.maxReassembledBytes)) {
        return SecError::TpBudgetExceeded;
    }

    if (finalOffset_ != std::numeric_limits<std::uint32_t>::max() &&
        start >= finalOffset_) {
        // A final segment was already accepted; anything at/after its end is
        // an append-after-last smuggling attempt.
        return SecError::TpAfterLast;
    }

    if (end > buffer_.size()) {
        buffer_.resize(end, 0U);
        covered_.resize(end, false);
    }

    // Reject any overlap, including duplicate retransmissions and partial
    // overlaps. Gaps are allowed until the final segment closes the stream.
    for (std::uint32_t i = start; i < end; ++i) {
        if (covered_[i]) {
            return SecError::TpOverlap;
        }
    }
    for (std::uint32_t i = start; i < end; ++i) {
        buffer_[i] = payload[i - start];
        covered_[i] = true;
    }

    ++fragmentCount_;

    if (!tpHeader.moreSegments) {
        finalOffset_ = end;
    }

    bool fullyCovered = !buffer_.empty() &&
        finalOffset_ != std::numeric_limits<std::uint32_t>::max();
    for (std::uint32_t i = 0; fullyCovered && i < finalOffset_; ++i) {
        if (!covered_[i]) {
            fullyCovered = false;
        }
    }
    if (fullyCovered && buffer_.size() != finalOffset_) {
        // Earlier segments must not extend beyond the declared final end.
        return SecError::TpOverlap;
    }

    if (!fullyCovered) {
        return std::vector<Byte>{};
    }

    completed_ = true;
    return buffer_;
}

TpReassemblyManager::TpReassemblyManager(TpLimits limits) noexcept
    : limits_(limits) {}

Result<TpProcessResult> TpReassemblyManager::process(
    const Byte* datagram, std::size_t size) {
    Result<SomeIpHeader> headerResult = parseSomeIpHeader(datagram, size);
    if (!headerResult.ok()) {
        return headerResult.error();
    }
    const SomeIpHeader header = headerResult.value();
    if (!header.isTp()) {
        return SecError::BadMessageType;
    }

    Result<TpHeader> tpResult = parseTpHeader(datagram + 16U, size - 16U);
    if (!tpResult.ok()) {
        return tpResult.error();
    }

    const TpStreamKey key = makeStreamKey(header);
    auto iterator = streams_.find(key);
    if (iterator == streams_.end()) {
        iterator = streams_
                       .emplace(key, TpReassembler(limits_))
                       .first;
    }

    constexpr std::size_t kTpHeaderSize = 4U;
    const Byte* payload = datagram + 16U + kTpHeaderSize;
    const std::size_t payloadSize = size - 16U - kTpHeaderSize;

    Result<std::vector<Byte>> segmentResult =
        iterator->second.addSegment(tpResult.value(), payload, payloadSize);
    if (!segmentResult.ok()) {
        streams_.erase(iterator);
        return segmentResult.error();
    }

    if (!iterator->second.completed()) {
        return TpProcessResult{true, {}};
    }

    // Rebuild a non-TP datagram carrying the full reassembled payload.
    SomeIpHeader rebuilt = header;
    const std::uint32_t payloadLength =
        static_cast<std::uint32_t>(segmentResult.value().size());
    rebuilt.messageType = static_cast<SomeIpMessageType>(
        static_cast<std::uint8_t>(header.messageType) & ~0x20U);
    rebuilt.length = payloadLength + 8U;

    std::vector<Byte> output = serializeSomeIpHeader(rebuilt);
    output.insert(output.end(), segmentResult.value().begin(),
                  segmentResult.value().end());
    streams_.erase(iterator);
    return TpProcessResult{false, std::move(output)};
}

}  // namespace someipsec
