#include "srv6/icmp.hpp"

#include "srv6/builder.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace srv6 {
namespace {

constexpr std::uint8_t kIcmpv6 = 58;
constexpr std::uint8_t kTimeExceeded = 3;
constexpr std::uint8_t kHopLimitExceeded = 0;
constexpr std::uint8_t kDefaultHopLimit = 64;

std::uint32_t sumWords(const std::uint8_t* data, std::size_t length,
                       std::uint32_t initial) noexcept {
    std::uint32_t sum = initial;
    std::size_t i = 0;
    for (; i + 1u < length; i += 2u) {
        sum += readBe16(data + i);
    }
    if (i < length) {
        sum += static_cast<std::uint32_t>(data[i]) << 8;
    }
    return sum;
}

std::uint16_t fold16(std::uint32_t sum) noexcept {
    while ((sum >> 16) != 0u) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return static_cast<std::uint16_t>(sum);
}

std::uint16_t checksum16(std::uint32_t sum) noexcept {
    return static_cast<std::uint16_t>(~fold16(sum) & 0xFFFFu);
}

std::uint32_t pseudoHeaderSum(const Ipv6Address& source, const Ipv6Address& destination,
                              std::size_t upper_layer_length) noexcept {
    std::uint32_t sum = 0;
    sum = sumWords(source.bytes(), 16u, sum);
    sum = sumWords(destination.bytes(), 16u, sum);
    sum += static_cast<std::uint32_t>(upper_layer_length >> 16);
    sum += static_cast<std::uint32_t>(upper_layer_length & 0xFFFFu);
    sum += static_cast<std::uint32_t>(kIcmpv6);
    return sum;
}

}  // namespace

Bytes buildIcmpv6TimeExceeded(const Packet& invoking_packet, const Ipv6Address& source,
                              const Ipv6Address& destination, std::size_t max_quote) {
    const Bytes& original = invoking_packet.bytes();
    const std::size_t quote_length = std::min(max_quote, original.size());
    const std::size_t message_length = 8u + quote_length;

    Bytes message(message_length, 0u);
    message[0] = kTimeExceeded;
    message[1] = kHopLimitExceeded;
    std::copy_n(original.begin(), quote_length, message.begin() + 8);

    std::uint32_t sum = pseudoHeaderSum(source, destination, message_length);
    sum = sumWords(message.data(), message.size(), sum);
    writeBe16(message.data() + 2u, checksum16(sum));

    return buildIpv6Packet(kIcmpv6, kDefaultHopLimit, source, destination, message);
}

bool verifyIcmpv6Checksum(const Packet& packet) {
    const ParseResult parsed = parse(packet);
    if (!parsed.ok || parsed.packet.upper_layer_protocol != kIcmpv6) {
        return false;
    }
    const std::size_t start = parsed.packet.upper_layer_offset;
    const std::size_t end = parsed.packet.packet_length;
    if (start + 8u > end || end > packet.size()) {
        return false;
    }
    const std::size_t length = end - start;
    std::uint32_t sum = pseudoHeaderSum(parsed.packet.source, parsed.packet.destination, length);
    sum = sumWords(packet.bytes().data() + start, length, sum);
    return checksum16(sum) == 0u;
}

}  // namespace srv6
