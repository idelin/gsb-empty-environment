#pragma once

#include "pgp/error.hpp"
#include "pgp/packet.hpp"
#include "pgp/types.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pgp {

struct AuditOptions {
    bool reject_weak_algorithms = true;
    bool reject_multiple_literal_packets = true;
    bool reject_plaintext_encrypted_mix = true;
    bool inspect_compressed_packets = true;
    std::uint64_t max_decompressed_bytes = 16ULL * 1024ULL * 1024ULL;
    std::uint32_t max_compression_depth = 8;
};

struct AuditFinding {
    ErrorCode code = ErrorCode::Ok;
    std::size_t packet_index = 0;
    std::size_t stream_offset = 0;
    std::string message;
};

struct AuditReport {
    std::vector<AuditFinding> findings;
    std::size_t packet_count = 0;
    std::size_t decrypted_or_parsed_compressed_bytes = 0;

    [[nodiscard]] bool ok() const noexcept { return findings.empty(); }
    [[nodiscard]] bool blocked() const noexcept { return !ok(); }
    [[nodiscard]] bool contains(ErrorCode code) const noexcept;
    [[nodiscard]] const AuditFinding* first(ErrorCode code = ErrorCode::Ok) const noexcept;
};

[[nodiscard]] AuditReport audit_message(
    const std::vector<Packet>& packets, const AuditOptions& options = AuditOptions{});

[[nodiscard]] AuditReport audit_message(
    ByteView input, const PacketLimits& limits = PacketLimits{},
    const AuditOptions& options = AuditOptions{});

[[nodiscard]] inline AuditReport audit_message(
    const Bytes& input, const PacketLimits& limits = PacketLimits{},
    const AuditOptions& options = AuditOptions{}) {
    return audit_message(ByteView(input), limits, options);
}

}  // namespace pgp
