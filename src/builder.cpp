#include "srv6/builder.hpp"

#include <algorithm>
#include <cstddef>

namespace srv6 {
namespace {

constexpr std::size_t kIpv6HeaderLength = 40;

}  // namespace

Bytes buildSrh(const SrhSpec& spec) {
    if (spec.segments.empty() || spec.segments.size() > 127u) {
        return {};
    }

    const std::size_t count = spec.segments.size();
    const std::size_t base = 8u + 16u * count + spec.tlvs.size();
    const std::size_t padding = (8u - (base % 8u)) % 8u;
    const std::size_t total = base + padding;
    if (total / 8u == 0u || total / 8u - 1u > 255u) {
        return {};
    }

    Bytes out(total, 0u);
    out[0] = spec.next_header;
    out[1] = static_cast<std::uint8_t>(total / 8u - 1u);
    out[2] = 4u;
    out[3] = spec.segments_left;
    out[4] = static_cast<std::uint8_t>(count - 1u);
    out[5] = spec.flags;
    writeBe16(out.data() + 6u, spec.tag);

    for (std::size_t i = 0; i < count; ++i) {
        spec.segments[i].writeTo(out.data() + 8u + 16u * i);
    }

    if (!spec.tlvs.empty()) {
        std::copy(spec.tlvs.begin(), spec.tlvs.end(),
                  out.begin() + static_cast<Bytes::difference_type>(8u + 16u * count));
    }

    std::size_t position = base;
    if (padding == 1u) {
        out[position] = 0u;  // Pad1
    } else if (padding >= 2u) {
        out[position] = 4u;  // PadN
        out[position + 1u] = static_cast<std::uint8_t>(padding - 2u);
    }

    return out;
}

Bytes buildIpv6Header(std::uint8_t next_header, std::uint8_t hop_limit,
                      const Ipv6Address& source, const Ipv6Address& destination,
                      std::size_t payload_length) {
    if (payload_length > 65535u) {
        return {};
    }
    Bytes out(kIpv6HeaderLength, 0u);
    const std::uint32_t first = 6u << 28;
    writeBe32(out.data(), first);
    writeBe16(out.data() + 4u, static_cast<std::uint16_t>(payload_length));
    out[6] = next_header;
    out[7] = hop_limit;
    source.writeTo(out.data() + 8u);
    destination.writeTo(out.data() + 24u);
    return out;
}

Bytes buildIpv6Packet(std::uint8_t next_header, std::uint8_t hop_limit,
                      const Ipv6Address& source, const Ipv6Address& destination,
                      const Bytes& payload) {
    Bytes out = buildIpv6Header(next_header, hop_limit, source, destination, payload.size());
    if (out.empty()) {
        return {};
    }
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

}  // namespace srv6
