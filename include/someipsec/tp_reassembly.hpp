#ifndef SOMEIPSEC_TP_REASSEMBLY_HPP
#define SOMEIPSEC_TP_REASSEMBLY_HPP

#include <cstdint>
#include <map>
#include <vector>

#include "someipsec/someip_header.hpp"
#include "someipsec/types.hpp"

namespace someipsec {

struct TpHeader {
    std::uint32_t offset;         // Byte offset, always 16-byte aligned.
    std::uint8_t reserved;        // Must be zero (three reserved bits).
    bool moreSegments;
};

// Parse the four-byte SOME/IP-TP header located immediately after the
// SOME/IP header. Wire layout:
//   bits 31..4  : 28-bit offset (byte position, multiples of 16)
//   bits  3..1  : three reserved bits, mandatory zero
//   bit      0  : More Segments flag
Result<TpHeader> parseTpHeader(const Byte* data, std::size_t size);

struct TpLimits {
    std::uint32_t maxReassembledBytes = 1024U * 1024U;
    std::uint32_t maxFragments = 1024U;
};

// One stream is identified by the tuple mandated by the SOME/IP
// specification: Service ID, Method ID, Client ID and Session ID.
struct TpStreamKey {
    std::uint16_t serviceId;
    std::uint16_t methodId;
    std::uint32_t clientId;
    std::uint16_t sessionId;

    bool operator<(const TpStreamKey& other) const noexcept {
        if (serviceId != other.serviceId) {
            return serviceId < other.serviceId;
        }
        if (methodId != other.methodId) {
            return methodId < other.methodId;
        }
        if (clientId != other.clientId) {
            return clientId < other.clientId;
        }
        return sessionId < other.sessionId;
    }
};

TpStreamKey makeStreamKey(const SomeIpHeader& header) noexcept;

// Stateful reassembly for a single SOME/IP-TP stream. The reassembler only
// receives the *post-TP-header* segment payloads and their parsed offsets.
class TpReassembler {
public:
    explicit TpReassembler(TpLimits limits = TpLimits{}) noexcept;

    // Adds a segment. Returns true with a populated buffer once the final
    // segment closes a fully covered, gap-free reassembled payload.
    Result<std::vector<Byte>> addSegment(const TpHeader& tpHeader,
                                         const Byte* payload,
                                         std::size_t payloadSize);

    std::uint32_t fragmentCount() const noexcept { return fragmentCount_; }
    bool completed() const noexcept { return completed_; }

private:
    TpLimits limits_;
    std::vector<Byte> buffer_;
    std::vector<bool> covered_;
    std::uint32_t fragmentCount_;
    std::uint32_t finalOffset_;
    bool completed_;
};

// Reassembly outcome at datagram granularity.
struct TpProcessResult {
    bool pending = false;          // More segments expected.
    std::vector<Byte> datagram;    // Populated only when reassembly finished.
};

// Tracks all concurrent TP streams for a gateway instance.
class TpReassemblyManager {
public:
    explicit TpReassemblyManager(TpLimits limits = TpLimits{}) noexcept;

    // Feed one complete UDP datagram that the caller already identified as a
    // TP message. Returns pending=true while the stream is incomplete.
    Result<TpProcessResult> process(const Byte* datagram, std::size_t size);

    std::size_t openStreamCount() const noexcept { return streams_.size(); }

private:
    TpLimits limits_;
    std::map<TpStreamKey, TpReassembler> streams_;
};

}  // namespace someipsec

#endif
