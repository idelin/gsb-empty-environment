#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

#include "psbpf/ringbuf.hpp"

namespace psbpf_test {

constexpr std::uint32_t kPacketMagic = 0x50534250U;  // 'PSBP'

// Wire header embedded in every test payload. All fields are uint32_t so the
// layout is fixed and memcpy-safe.
struct PacketHeader {
  std::uint32_t magic;
  std::uint32_t producer;
  std::uint32_t local_seq;
  std::uint32_t total_length;
};

inline std::vector<std::uint8_t> make_packet(std::uint32_t producer,
                                             std::uint32_t local_seq,
                                             std::size_t body_length) {
  const std::size_t total = sizeof(PacketHeader) + body_length;
  std::vector<std::uint8_t> packet(total);
  const PacketHeader header{kPacketMagic, producer, local_seq,
                            static_cast<std::uint32_t>(total)};
  std::memcpy(packet.data(), &header, sizeof(header));
  for (std::size_t i = sizeof(PacketHeader); i < total; ++i) {
    packet[i] = static_cast<std::uint8_t>(
        (header.producer * 131U + header.local_seq * 17U +
         static_cast<std::uint32_t>(i * 3U)) &
        0xFFU);
  }
  return packet;
}

// Validates magic, length and every payload byte against the deterministic
// pattern. On success fills the decoded producer/local sequence.
inline bool verify_packet_bytes(const std::uint8_t* data, std::size_t size,
                                std::uint32_t& producer_out,
                                std::uint32_t& sequence_out) {
  if (data == nullptr || size < sizeof(PacketHeader)) return false;
  PacketHeader header;
  std::memcpy(&header, data, sizeof(header));
  if (header.magic != kPacketMagic) return false;
  if (header.total_length != static_cast<std::uint32_t>(size)) return false;
  for (std::size_t i = sizeof(PacketHeader); i < size; ++i) {
    const std::uint8_t expected = static_cast<std::uint8_t>(
        (header.producer * 131U + header.local_seq * 17U +
         static_cast<std::uint32_t>(i * 3U)) &
        0xFFU);
    if (data[i] != expected) return false;
  }
  producer_out = header.producer;
  sequence_out = header.local_seq;
  return true;
}

inline bool verify_event(const psbpf::Event& event,
                         std::uint32_t& producer_out,
                         std::uint32_t& sequence_out) {
  return verify_packet_bytes(event.payload.data(), event.payload.size(),
                             producer_out, sequence_out);
}

}  // namespace psbpf_test
