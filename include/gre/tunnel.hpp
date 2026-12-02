#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "gre/codec.hpp"
#include "gre/reorder.hpp"

namespace gre {

struct TunnelConfig {
    ReorderConfig reorder{};
};

struct TunnelStats {
    ReorderStats reorder{};
    std::uint64_t parse_failures = 0;
    std::uint64_t checksum_failures = 0;
    std::uint64_t non_sequence_packets = 0;
    std::uint64_t sequence_packets = 0;
};

struct IngressResult {
    bool accepted = false;
    GreError parse_error = GreError::kOk;
    ReorderResult reorder{};
    // Packets delivered straight to the upper layer (S flag absent), in
    // addition to any reordered events inside `reorder.delivered`.
    std::vector<ReorderEvent> passthrough;
};

// Embeddable tunnel forwarding entry point: strict GRE parsing followed by
// per-Key sequence reordering. All time is supplied by the caller.
class TunnelEngine {
public:
    explicit TunnelEngine(TunnelConfig config = {})
        : window_(config.reorder) {}

    IngressResult ingress(const std::uint8_t* packet,
                          std::size_t length,
                          std::uint64_t now_tick) {
        IngressResult result;
        const DecodeResult decoded = decode(packet, length);
        if (!decoded) {
            result.parse_error = decoded.error;
            ++stats_.parse_failures;
            if (decoded.error == GreError::kBadChecksum) {
                ++stats_.checksum_failures;
            }
            return result;
        }
        result.accepted = true;

        if (!decoded.header.sequence_present) {
            ++stats_.non_sequence_packets;
            ReorderEvent event;
            event.key = decoded.header.key_present ? decoded.header.key : 0;
            event.sequence = 0;
            event.payload.assign(decoded.payload,
                                 decoded.payload + decoded.payload_length);
            result.passthrough.push_back(std::move(event));
            return result;
        }

        ++stats_.sequence_packets;
        const std::uint32_t key = decoded.header.key_present ? decoded.header.key : 0;
        result.reorder = window_.ingest(key,
                                        decoded.header.sequence,
                                        decoded.payload,
                                        decoded.payload_length,
                                        now_tick);
        return result;
    }

    IngressResult ingress(const std::vector<std::uint8_t>& packet,
                          std::uint64_t now_tick) {
        return ingress(packet.data(), packet.size(), now_tick);
    }

    // Drives timeout-based gap advancement without new arrivals.
    ReorderResult poll_timeouts(std::uint64_t now_tick) {
        return window_.poll(now_tick);
    }

    TunnelStats stats() noexcept {
        stats_.reorder = window_.stats();
        return stats_;
    }

    const ReorderWindow& reorder_window() const noexcept { return window_; }

    void reset() {
        window_.reset();
        stats_ = TunnelStats{};
    }

private:
    ReorderWindow window_;
    TunnelStats stats_;
};

}  // namespace gre
