// SPDX-License-Identifier: MIT
//
// Strict DOE data-object framing.
//
// FrameDecoder is a state machine fed one 32-bit mailbox DW at a time (the
// exact granularity of writes/reads to the DOE Write/Read Data Mailbox
// registers). It enforces the declared Length boundary while reassembling the
// payload; a DW beyond the declared length is a PayloadOverflow and a missing
// tail leaves the decoder in NeedMoreData until the stream ends.

#pragma once

#include "doe/types.hpp"
#include "doe/whitelist.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace doe {

// Decode a complete, self-contained frame buffer. The buffer must contain
// exactly one frame: shorter than declared -> TruncatedObject, longer ->
// TrailingData. Policy limits are applied to the header length.
Result<DoeDataObject> parseFrame(const std::uint8_t* data, std::size_t size,
                                 const PolicyLimits& limits = PolicyLimits{});

Result<DoeDataObject> parseFrame(const std::vector<std::uint8_t>& buffer,
                                 const PolicyLimits& limits = PolicyLimits{});

// Build a DW-aligned frame from a protocol id and arbitrary payload bytes.
// Unaligned payloads are zero-padded to a 4-byte boundary (DOE objects are
// DW sequences); the padding is reflected in the header Length.
Result<std::vector<std::uint8_t>> encodeFrame(ProtocolId protocol,
                                              const std::uint8_t* payload,
                                              std::size_t payload_size);

Result<std::vector<std::uint8_t>> encodeFrame(ProtocolId protocol,
                                              const std::vector<std::uint8_t>& payload);

// Streaming DW/byte reassembler for a single DOE object. One instance must be
// owned by exactly one mailbox session; never share a decoder between parties.
class FrameDecoder {
public:
    FrameDecoder();
    explicit FrameDecoder(PolicyLimits limits);

    void reset();

    // Feed one mailbox DW (value as read/written through the config-space
    // DW register, with spec bit layout). Returns false only when the feed is
    // rejected as malformed (sticky error()); a successfully accepted DW -
    // including intermediate fragments - returns true. Use finished() to test
    // object completion and takeObject() to retrieve it.
    bool pushDword(std::uint32_t dword, Status* error = nullptr);

    // Feed little-endian byte stream (e.g. a config-space byte view). Partial
    // trailing bytes are retained until enough bytes arrive for a DW.
    bool pushBytes(const std::uint8_t* data, std::size_t size,
                   Status* error = nullptr);

    bool finished() const noexcept { return stage_ == Stage::Done; }
    bool failed() const noexcept { return stage_ == Stage::Error; }
    bool awaitingData() const noexcept {
        return stage_ == Stage::Header0 || stage_ == Stage::Header1 ||
               stage_ == Stage::Body;
    }

    // Valid only when finished().
    const DoeDataObject& object() const noexcept { return object_; }
    DoeDataObject takeObject();

    const Status& error() const noexcept { return error_; }
    std::uint32_t dwordsSeen() const noexcept { return dwords_seen_; }
    std::uint32_t expectedDwords() const noexcept { return expected_dwords_; }
    std::size_t pendingBytes() const noexcept { return byte_pending_.size(); }

private:
    enum class Stage { Header0, Header1, Body, Done, Error };

    void fail(ErrorCode code, std::string message);
    bool consumeHeader1(std::uint32_t word1);
    void appendPayloadDword(std::uint32_t dword);
    void completeObject();

    PolicyLimits limits_;
    Stage stage_ = Stage::Header0;
    Status error_;
    DoeDataObject object_;
    std::vector<std::uint8_t> byte_pending_;
    std::uint32_t dwords_seen_ = 0;
    std::uint32_t expected_dwords_ = 0;
};

} // namespace doe
