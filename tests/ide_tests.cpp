#include "pcie_ide/ide.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;

#define CHECK_TRUE(condition)                                                \
  do {                                                                       \
    if (!(condition)) {                                                      \
      std::cerr << __FILE__ << ":" << __LINE__ << ": check failed: "         \
                << #condition << '\n';                                       \
      ++failures;                                                            \
    }                                                                        \
  } while (false)

#define CHECK_STATUS(expression, expected)                                   \
  do {                                                                       \
    const ::pcie_ide::Status status_ = (expression);                         \
    if (status_.code() != (expected)) {                                      \
      std::cerr << __FILE__ << ":" << __LINE__ << ": expected "              \
                << static_cast<int>(expected) << " but got "                 \
                << static_cast<int>(status_.code()) << " ("                  \
                << status_.message() << ")\n";                               \
      ++failures;                                                            \
    }                                                                        \
  } while (false)

constexpr std::uint64_t kAddressBase = 0x10000000ULL;
constexpr std::uint64_t kAddressLimit = 0x10000FFCULL;
constexpr std::uint16_t kRidFirst = 0x0100U;
constexpr std::uint16_t kRidLast = 0x0107U;

std::uint64_t mix(std::uint64_t hash, std::uint64_t value) {
  hash ^= value + 0x9E3779B97F4A7C15ULL + (hash << 6U) + (hash >> 2U);
  return hash;
}

struct FakeCrypto {
  std::size_t open_calls = 0U;
  std::size_t seal_calls = 0U;

  static std::uint64_t metadataHash(const pcie_ide::AesGcmParams& params) {
    std::uint64_t hash = 0xCBF29CE484222325ULL;
    hash = mix(hash, params.stream_id);
    hash = mix(hash, static_cast<std::uint8_t>(params.direction));
    hash = mix(hash, static_cast<std::uint8_t>(params.sub_stream));
    hash = mix(hash, static_cast<std::uint8_t>(params.key_set));
    hash = mix(hash, params.key_slot);
    for (const std::uint8_t byte : params.iv) {
      hash = mix(hash, byte);
    }
    return hash;
  }

  static std::array<std::uint8_t, pcie_ide::kMacSize> makeTag(
      const pcie_ide::AesGcmParams& params,
      pcie_ide::ByteSpan ciphertext) {
    std::uint64_t hash = metadataHash(params);
    for (std::size_t i = 0U; i < params.aad.size; ++i) {
      hash = mix(hash, params.aad.data[i]);
    }
    for (std::size_t i = 0U; i < ciphertext.size; ++i) {
      hash = mix(hash, ciphertext.data[i]);
    }
    hash = mix(hash, ciphertext.size);

    std::array<std::uint8_t, pcie_ide::kMacSize> tag{};
    for (std::size_t i = 0U; i < tag.size(); ++i) {
      const std::uint64_t shifted =
          hash >> static_cast<unsigned>((i % 8U) * 8U);
      tag[i] = static_cast<std::uint8_t>(shifted & 0xFFU);
      if ((i % 8U) == 7U) {
        hash = mix(hash, i);
      }
    }
    return tag;
  }

  static bool open(void* context, const pcie_ide::AesGcmParams& params,
                   pcie_ide::ByteSpan ciphertext,
                   pcie_ide::MutableByteSpan plaintext) noexcept {
    auto* self = static_cast<FakeCrypto*>(context);
    ++self->open_calls;
    const auto expected = makeTag(params, ciphertext);
    if (expected != params.tag) {
      return false;
    }
    if (!plaintext.empty() && plaintext.size == ciphertext.size) {
      std::copy(ciphertext.data, ciphertext.data + ciphertext.size,
                plaintext.data);
    }
    return true;
  }

  static bool seal(void* context, const pcie_ide::AesGcmParams& params,
                   pcie_ide::ByteSpan plaintext,
                   pcie_ide::MutableByteSpan ciphertext,
                   std::array<std::uint8_t, pcie_ide::kMacSize>& tag) noexcept {
    auto* self = static_cast<FakeCrypto*>(context);
    ++self->seal_calls;
    if (ciphertext.size != plaintext.size) {
      return false;
    }
    if (plaintext.size != 0U) {
      std::copy(plaintext.data, plaintext.data + plaintext.size,
                ciphertext.data);
    }
    tag = makeTag(params, plaintext);
    return true;
  }
};

struct PacketSpec {
  bool ide = true;
  bool mac = true;
  pcie_ide::StreamId prefix_stream_id = 1U;
  pcie_ide::Direction direction = pcie_ide::Direction::Downstream;
  pcie_ide::SubStream sub_stream = pcie_ide::SubStream::Posted;
  pcie_ide::KeySet key_set = pcie_ide::KeySet::Zero;
  std::uint8_t key_slot = 0U;
  std::uint64_t counter = 0U;
  std::uint64_t address = kAddressBase;
  std::uint16_t requester_id = kRidFirst;
  bool write = true;
  bool four_dword_header = true;
  std::uint32_t read_dwords = 1U;
  std::vector<std::uint8_t> payload = {0x11U, 0x22U, 0x33U, 0x44U};
  std::uint8_t reserved_byte2 = 0U;
  std::uint8_t reserved_byte3 = 0U;
  bool corrupt_tag = false;
};

void write16(std::vector<std::uint8_t>& bytes, std::size_t offset,
             std::uint16_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value & 0xFFU);
  bytes[offset + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

void write32(std::vector<std::uint8_t>& bytes, std::size_t offset,
             std::uint32_t value) {
  for (std::size_t i = 0U; i < 4U; ++i) {
    bytes[offset + i] = static_cast<std::uint8_t>(
        (value >> static_cast<unsigned>(i * 8U)) & 0xFFU);
  }
}

std::vector<std::uint8_t> buildPacket(const PacketSpec& spec,
                                      FakeCrypto& crypto) {
  std::vector<std::uint8_t> packet;
  if (spec.ide) {
    pcie_ide::IdePrefix prefix{};
    prefix.stream_id = spec.prefix_stream_id;
    prefix.key_set = spec.key_set;
    prefix.sub_stream = spec.sub_stream;
    prefix.mac_present = spec.mac;
    std::array<std::uint8_t, pcie_ide::kIdePrefixSize> prefix_bytes{};
    const pcie_ide::Status prefix_status =
        pcie_ide::makeIdePrefix(prefix, prefix_bytes);
    CHECK_STATUS(prefix_status, pcie_ide::ErrorCode::Ok);
    packet.insert(packet.end(), prefix_bytes.begin(), prefix_bytes.end());
    packet[2] = static_cast<std::uint8_t>(packet[2] | spec.reserved_byte2);
    packet[3] = spec.reserved_byte3;
  }

  const std::size_t header_offset = packet.size();
  const std::size_t header_bytes = spec.four_dword_header ? 16U : 12U;
  packet.resize(header_offset + header_bytes, 0U);
  if (spec.write) {
    packet[header_offset] = spec.four_dword_header ? 0x60U : 0x40U;
  } else {
    packet[header_offset] = spec.four_dword_header ? 0x20U : 0x00U;
  }

  const std::uint32_t length_dwords =
      spec.write
          ? static_cast<std::uint32_t>(spec.payload.size() / 4U)
          : spec.read_dwords;
  packet[header_offset + 2U] =
      static_cast<std::uint8_t>((length_dwords >> 8U) & 0x03U);
  packet[header_offset + 3U] =
      static_cast<std::uint8_t>(length_dwords & 0xFFU);
  write16(packet, header_offset + 4U, spec.requester_id);
  write32(packet, header_offset + 8U,
          static_cast<std::uint32_t>(spec.address & 0xFFFFFFFFULL));
  if (spec.four_dword_header) {
    write32(packet, header_offset + 12U,
            static_cast<std::uint32_t>((spec.address >> 32U) &
                                       0xFFFFFFFFULL));
  }

  if (!spec.ide || !spec.mac) {
    if (spec.write) {
      packet.insert(packet.end(), spec.payload.begin(), spec.payload.end());
    }
    return packet;
  }

  pcie_ide::AesGcmParams params{};
  params.stream_id = spec.prefix_stream_id;
  params.direction = spec.direction;
  params.sub_stream = spec.sub_stream;
  params.key_set = spec.key_set;
  params.key_slot = spec.key_slot;
  params.iv = pcie_ide::makeInvocationIv(
      spec.prefix_stream_id, spec.direction, spec.sub_stream, spec.counter);
  params.aad = pcie_ide::ByteSpan(packet.data(), packet.size());

  std::vector<std::uint8_t> ciphertext(spec.payload.size());
  std::array<std::uint8_t, pcie_ide::kMacSize> tag{};
  const pcie_ide::ByteSpan plaintext =
      spec.payload.empty()
          ? pcie_ide::ByteSpan()
          : pcie_ide::ByteSpan(spec.payload.data(), spec.payload.size());
  const pcie_ide::MutableByteSpan output =
      ciphertext.empty()
          ? pcie_ide::MutableByteSpan()
          : pcie_ide::MutableByteSpan(ciphertext.data(), ciphertext.size());
  const bool sealed =
      FakeCrypto::seal(&crypto, params, plaintext, output, tag);
  CHECK_TRUE(sealed);
  packet.insert(packet.end(), ciphertext.begin(), ciphertext.end());
  if (spec.corrupt_tag) {
    tag[0] = static_cast<std::uint8_t>(tag[0] ^ 0x80U);
  }
  packet.insert(packet.end(), tag.begin(), tag.end());
  return packet;
}

pcie_ide::StreamConfig makeConfig(
    pcie_ide::StreamId stream_id = 1U,
    pcie_ide::StreamKind kind = pcie_ide::StreamKind::Selective,
    std::uint64_t max_tlp_count = UINT64_MAX) {
  pcie_ide::StreamConfig config{};
  config.stream_id = stream_id;
  config.kind = kind;
  config.secure_downstream = true;
  config.secure_upstream = true;
  config.initial_key_set = pcie_ide::KeySet::Zero;
  config.initial_key_slot.key_slot = 0U;
  config.initial_key_slot.initial_counter = 0U;
  config.initial_key_slot.max_tlp_count = max_tlp_count;
  if (kind == pcie_ide::StreamKind::Selective) {
    pcie_ide::IdeAssociation association{};
    association.address_base = kAddressBase;
    association.address_limit = kAddressLimit;
    association.requester_id_first = kRidFirst;
    association.requester_id_last = kRidLast;
    config.associations.push_back(association);
  }
  return config;
}

struct Verifier {
  FakeCrypto crypto{};
  pcie_ide::IdeVerifier ide{pcie_ide::AesGcmCallbacks{&FakeCrypto::open,
                                                       &FakeCrypto::seal},
                            &crypto};
};

void testCompliantTlpAndIndependentCounters() {
  Verifier verifier;
  CHECK_STATUS(verifier.ide.addStream(makeConfig()),
               pcie_ide::ErrorCode::Ok);

  PacketSpec write{};
  write.payload = {0xDEU, 0xADU, 0xBEU, 0xEFU,
                   0x01U, 0x02U, 0x03U, 0x04U};
  write.address = kAddressBase + 0x100U;
  write.requester_id = 0x0101U;
  std::vector<std::uint8_t> packet = buildPacket(write, verifier.crypto);

  std::array<std::uint8_t, 8> plaintext{};
  pcie_ide::VerifiedTlp verified{};
  CHECK_STATUS(verifier.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size()),
                   pcie_ide::MutableByteSpan(plaintext), &verified),
               pcie_ide::ErrorCode::Ok);
  CHECK_TRUE(verified.ide_protected);
  CHECK_TRUE(verified.invocation_counter == 0U);
  CHECK_TRUE(verified.header.kind == pcie_ide::TlpKind::MemoryWrite);
  CHECK_TRUE(std::equal(plaintext.begin(), plaintext.end(),
                        write.payload.begin()));

  PacketSpec read{};
  read.write = false;
  read.sub_stream = pcie_ide::SubStream::NonPosted;
  read.read_dwords = 4U;
  read.counter = 0U;
  read.payload.clear();
  packet = buildPacket(read, verifier.crypto);
  CHECK_STATUS(verifier.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::Ok);

  PacketSpec read_3dw{};
  read_3dw.write = false;
  read_3dw.four_dword_header = false;
  read_3dw.sub_stream = pcie_ide::SubStream::NonPosted;
  read_3dw.address = kAddressBase + 0x40U;
  read_3dw.read_dwords = 1U;
  read_3dw.counter = 1U;
  read_3dw.payload.clear();
  packet = buildPacket(read_3dw, verifier.crypto);
  CHECK_STATUS(verifier.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::Ok);

  PacketSpec upstream{};
  upstream.direction = pcie_ide::Direction::Upstream;
  upstream.counter = 0U;
  packet = buildPacket(upstream, verifier.crypto);
  CHECK_STATUS(verifier.ide.verifyTlp(
                   1U, pcie_ide::Direction::Upstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::Ok);
  CHECK_TRUE(!verifier.ide.fused());
}

void testSeamlessKeySetRotation() {
  Verifier verifier;
  CHECK_STATUS(verifier.ide.addStream(makeConfig()),
               pcie_ide::ErrorCode::Ok);

  PacketSpec k0{};
  k0.counter = 0U;
  std::vector<std::uint8_t> packet = buildPacket(k0, verifier.crypto);
  CHECK_STATUS(verifier.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::Ok);

  pcie_ide::KeySlotConfig k1_config{};
  k1_config.key_slot = 1U;
  k1_config.initial_counter = 0U;
  pcie_ide::IdeKmEvent go{};
  go.operation = pcie_ide::IdeKmOperation::KeySetGo;
  go.stream_id = 1U;
  go.direction = pcie_ide::Direction::Downstream;
  go.key_set = pcie_ide::KeySet::One;
  go.key_slot = k1_config;
  CHECK_STATUS(verifier.ide.applyIdeKmEvent(go),
               pcie_ide::ErrorCode::Ok);

  PacketSpec k1{};
  k1.key_set = pcie_ide::KeySet::One;
  k1.key_slot = 1U;
  k1.counter = 0U;
  packet = buildPacket(k1, verifier.crypto);
  CHECK_STATUS(verifier.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::Ok);

  k0.counter = 1U;
  packet = buildPacket(k0, verifier.crypto);
  CHECK_STATUS(verifier.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::Ok);

  pcie_ide::IdeKmEvent stop{};
  stop.operation = pcie_ide::IdeKmOperation::KeySetStop;
  stop.stream_id = 1U;
  stop.direction = pcie_ide::Direction::Downstream;
  stop.key_set = pcie_ide::KeySet::Zero;
  CHECK_STATUS(verifier.ide.applyIdeKmEvent(stop),
               pcie_ide::ErrorCode::Ok);

  k1.counter = 1U;
  packet = buildPacket(k1, verifier.crypto);
  CHECK_STATUS(verifier.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::Ok);
  CHECK_TRUE(!verifier.ide.fused());
}

void testPlaintextInjection() {
  Verifier verifier;
  CHECK_STATUS(verifier.ide.addStream(makeConfig()),
               pcie_ide::ErrorCode::Ok);
  PacketSpec plaintext{};
  plaintext.ide = false;
  std::vector<std::uint8_t> packet =
      buildPacket(plaintext, verifier.crypto);
  CHECK_STATUS(verifier.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::PlaintextTlpRejected);
  CHECK_TRUE(verifier.ide.fused());
  CHECK_TRUE(verifier.ide.fuseRecord().reason ==
             pcie_ide::ErrorCode::PlaintextTlpRejected);
  CHECK_TRUE(verifier.crypto.open_calls == 0U);

  Verifier insecure;
  pcie_ide::StreamConfig config = makeConfig();
  config.secure_downstream = false;
  CHECK_STATUS(insecure.ide.addStream(config), pcie_ide::ErrorCode::Ok);
  packet = buildPacket(plaintext, insecure.crypto);
  CHECK_STATUS(insecure.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::Ok);
}

void testReplayAndRollback() {
  Verifier verifier;
  CHECK_STATUS(verifier.ide.addStream(makeConfig()),
               pcie_ide::ErrorCode::Ok);
  PacketSpec first{};
  std::vector<std::uint8_t> first_packet =
      buildPacket(first, verifier.crypto);
  CHECK_STATUS(verifier.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(first_packet.data(),
                                      first_packet.size())),
               pcie_ide::ErrorCode::Ok);
  CHECK_STATUS(verifier.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(first_packet.data(),
                                      first_packet.size())),
               pcie_ide::ErrorCode::ReplayDetected);
  CHECK_TRUE(verifier.ide.fused());

  Verifier rollback;
  CHECK_STATUS(rollback.ide.addStream(makeConfig()),
               pcie_ide::ErrorCode::Ok);
  std::vector<std::uint8_t> packet0 =
      buildPacket(first, rollback.crypto);
  PacketSpec second{};
  second.counter = 1U;
  std::vector<std::uint8_t> packet1 =
      buildPacket(second, rollback.crypto);
  CHECK_STATUS(rollback.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet0.data(), packet0.size())),
               pcie_ide::ErrorCode::Ok);
  CHECK_STATUS(rollback.ide.verifyTlpAtCounter(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet1.data(), packet1.size()), 0U),
               pcie_ide::ErrorCode::SequenceRollback);
  CHECK_TRUE(rollback.ide.fuseRecord().reason ==
             pcie_ide::ErrorCode::SequenceRollback);
}

void testKeySlotStopAndExhaustion() {
  Verifier stopped;
  CHECK_STATUS(stopped.ide.addStream(makeConfig()),
               pcie_ide::ErrorCode::Ok);
  PacketSpec packet_spec{};
  std::vector<std::uint8_t> packet =
      buildPacket(packet_spec, stopped.crypto);
  CHECK_STATUS(stopped.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::Ok);
  CHECK_STATUS(stopped.ide.keySetStop(1U, pcie_ide::Direction::Downstream,
                                      pcie_ide::KeySet::Zero),
               pcie_ide::ErrorCode::Ok);
  packet_spec.counter = 1U;
  packet = buildPacket(packet_spec, stopped.crypto);
  CHECK_STATUS(stopped.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::KeySetStopped);
  CHECK_TRUE(stopped.ide.fused());

  Verifier exhausted;
  CHECK_STATUS(exhausted.ide.addStream(makeConfig(1U,
                                                   pcie_ide::StreamKind::Selective,
                                                   2U)),
               pcie_ide::ErrorCode::Ok);
  packet_spec.counter = 0U;
  packet = buildPacket(packet_spec, exhausted.crypto);
  CHECK_STATUS(exhausted.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::Ok);
  packet_spec.counter = 1U;
  packet = buildPacket(packet_spec, exhausted.crypto);
  CHECK_STATUS(exhausted.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::Ok);
  CHECK_TRUE(!exhausted.ide.fused());
  packet_spec.counter = 2U;
  packet = buildPacket(packet_spec, exhausted.crypto);
  CHECK_STATUS(exhausted.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::KeySlotExhausted);
  CHECK_TRUE(exhausted.ide.fused());
}

void testSelectiveAddressAndRidBinding() {
  Verifier verifier;
  CHECK_STATUS(verifier.ide.addStream(makeConfig()),
               pcie_ide::ErrorCode::Ok);

  PacketSpec wrong_stream{};
  wrong_stream.prefix_stream_id = 2U;
  std::vector<std::uint8_t> packet =
      buildPacket(wrong_stream, verifier.crypto);
  CHECK_STATUS(verifier.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::StreamIdMismatch);
  CHECK_TRUE(verifier.ide.fuseRecord().reason ==
             pcie_ide::ErrorCode::StreamIdMismatch);

  Verifier address_verifier;
  CHECK_STATUS(address_verifier.ide.addStream(makeConfig()),
               pcie_ide::ErrorCode::Ok);
  PacketSpec wrong_address{};
  wrong_address.address = kAddressLimit + 0x100U;
  packet = buildPacket(wrong_address, address_verifier.crypto);
  CHECK_STATUS(address_verifier.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::AddressOutOfRange);
  CHECK_TRUE(address_verifier.ide.fuseRecord().reason ==
             pcie_ide::ErrorCode::AddressOutOfRange);

  Verifier rid_verifier;
  CHECK_STATUS(rid_verifier.ide.addStream(makeConfig()),
               pcie_ide::ErrorCode::Ok);
  PacketSpec wrong_rid{};
  wrong_rid.requester_id = 0x0200U;
  packet = buildPacket(wrong_rid, rid_verifier.crypto);
  CHECK_STATUS(rid_verifier.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::RequesterIdOutOfRange);
  CHECK_TRUE(rid_verifier.ide.fuseRecord().reason ==
             pcie_ide::ErrorCode::RequesterIdOutOfRange);

  Verifier multi_stream;
  CHECK_STATUS(multi_stream.ide.addStream(makeConfig(1U)),
               pcie_ide::ErrorCode::Ok);
  CHECK_STATUS(multi_stream.ide.addStream(makeConfig(2U)),
               pcie_ide::ErrorCode::Ok);
  PacketSpec stream_two{};
  stream_two.prefix_stream_id = 2U;
  packet = buildPacket(stream_two, multi_stream.crypto);
  CHECK_STATUS(multi_stream.ide.verifyTlp(
                   2U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::Ok);
  PacketSpec stream_one{};
  packet = buildPacket(stream_one, multi_stream.crypto);
  CHECK_STATUS(multi_stream.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::Ok);
  CHECK_TRUE(!multi_stream.ide.fused());
}

void testReservedAndClassificationRejection() {
  Verifier reserved;
  CHECK_STATUS(reserved.ide.addStream(makeConfig()),
               pcie_ide::ErrorCode::Ok);
  PacketSpec spec{};
  spec.reserved_byte3 = 1U;
  std::vector<std::uint8_t> packet =
      buildPacket(spec, reserved.crypto);
  CHECK_STATUS(reserved.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::ReservedBitsSet);
  CHECK_TRUE(reserved.ide.fused());

  Verifier reserved_bit0;
  CHECK_STATUS(reserved_bit0.ide.addStream(makeConfig()),
               pcie_ide::ErrorCode::Ok);
  PacketSpec bit0_spec{};
  bit0_spec.reserved_byte2 = 0x01U;
  packet = buildPacket(bit0_spec, reserved_bit0.crypto);
  CHECK_STATUS(reserved_bit0.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::ReservedBitsSet);

  Verifier invalid_prefix;
  CHECK_STATUS(invalid_prefix.ide.addStream(makeConfig()),
               pcie_ide::ErrorCode::Ok);
  PacketSpec prefix_spec{};
  packet = buildPacket(prefix_spec, invalid_prefix.crypto);
  packet[0] = 0x91U;
  CHECK_STATUS(invalid_prefix.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::InvalidPrefixType);

  Verifier no_mac;
  CHECK_STATUS(no_mac.ide.addStream(makeConfig()),
               pcie_ide::ErrorCode::Ok);
  PacketSpec no_mac_spec{};
  no_mac_spec.mac = false;
  packet = buildPacket(no_mac_spec, no_mac.crypto);
  CHECK_STATUS(no_mac.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::MacNotPresent);

  Verifier classification;
  CHECK_STATUS(classification.ide.addStream(makeConfig()),
               pcie_ide::ErrorCode::Ok);
  PacketSpec read{};
  read.write = false;
  read.payload.clear();
  read.sub_stream = pcie_ide::SubStream::Posted;
  packet = buildPacket(read, classification.crypto);
  CHECK_STATUS(classification.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::SubStreamMismatch);
  CHECK_TRUE(classification.ide.fused());

  Verifier corrupt;
  CHECK_STATUS(corrupt.ide.addStream(makeConfig()),
               pcie_ide::ErrorCode::Ok);
  PacketSpec bad_mac{};
  bad_mac.corrupt_tag = true;
  packet = buildPacket(bad_mac, corrupt.crypto);
  CHECK_STATUS(corrupt.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::MacVerificationFailed);
  CHECK_TRUE(corrupt.ide.fused());
}

void testMissingAssociationAndTruncation() {
  Verifier missing;
  pcie_ide::StreamConfig selective = makeConfig();
  selective.associations.clear();
  CHECK_STATUS(missing.ide.addStream(selective), pcie_ide::ErrorCode::Ok);
  PacketSpec spec{};
  std::vector<std::uint8_t> packet =
      buildPacket(spec, missing.crypto);
  CHECK_STATUS(missing.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::AddressAssociationMissing);

  Verifier truncated;
  CHECK_STATUS(truncated.ide.addStream(makeConfig()),
               pcie_ide::ErrorCode::Ok);
  packet = buildPacket(spec, truncated.crypto);
  packet.pop_back();
  CHECK_STATUS(truncated.ide.verifyTlp(
                   1U, pcie_ide::Direction::Downstream,
                   pcie_ide::ByteSpan(packet.data(), packet.size())),
               pcie_ide::ErrorCode::BufferTooShort);
}

void testPrefixBuilderValidation() {
  pcie_ide::IdePrefix prefix{};
  prefix.stream_id = 0xA5U;
  prefix.key_set = pcie_ide::KeySet::One;
  prefix.sub_stream = pcie_ide::SubStream::Completion;
  prefix.mac_present = true;
  prefix.trusted = true;
  std::array<std::uint8_t, pcie_ide::kIdePrefixSize> bytes{};
  CHECK_STATUS(pcie_ide::makeIdePrefix(prefix, bytes),
               pcie_ide::ErrorCode::Ok);
  CHECK_TRUE(bytes[0] == pcie_ide::kIdePrefixByte0);
  pcie_ide::IdePrefix parsed{};
  CHECK_STATUS(
      pcie_ide::parseIdePrefix(
          pcie_ide::ByteSpan(bytes.data(), bytes.size()), parsed),
      pcie_ide::ErrorCode::Ok);
  CHECK_TRUE(parsed.stream_id == prefix.stream_id);
  CHECK_TRUE(parsed.key_set == pcie_ide::KeySet::One);
  CHECK_TRUE(parsed.sub_stream == pcie_ide::SubStream::Completion);
  CHECK_TRUE(parsed.mac_present);
}

void testIvLayout() {
  const pcie_ide::Iv96 iv = pcie_ide::makeInvocationIv(
      0x5AU, pcie_ide::Direction::Upstream, pcie_ide::SubStream::Completion,
      0x0102030405060708ULL);
  CHECK_TRUE(iv[2] == 0x5AU);
  CHECK_TRUE(iv[3] == 0xA0U);
  CHECK_TRUE(iv[4] == 0x01U);
  CHECK_TRUE(iv[11] == 0x08U);
}

void testParserRobustness() {
  std::array<std::uint8_t, 64> bytes{};
  std::uint32_t state = 0xC001D00DU;
  for (std::size_t length = 0U; length <= bytes.size(); ++length) {
    for (std::size_t round = 0U; round < 32U; ++round) {
      for (std::uint8_t& byte : bytes) {
        state = state * 1664525U + 1013904223U;
        byte = static_cast<std::uint8_t>((state >> 24U) & 0xFFU);
      }
      pcie_ide::ParsedTlp parsed{};
      (void)pcie_ide::parseTlp(
          pcie_ide::ByteSpan(bytes.data(), length), parsed);
      pcie_ide::IdePrefix prefix{};
      (void)pcie_ide::parseIdePrefix(
          pcie_ide::ByteSpan(bytes.data(), length), prefix);
    }
  }
}

}  // namespace

int main() {
  testCompliantTlpAndIndependentCounters();
  testSeamlessKeySetRotation();
  testPlaintextInjection();
  testReplayAndRollback();
  testKeySlotStopAndExhaustion();
  testSelectiveAddressAndRidBinding();
  testReservedAndClassificationRejection();
  testMissingAssociationAndTruncation();
  testPrefixBuilderValidation();
  testIvLayout();
  testParserRobustness();

  if (failures != 0) {
    std::cerr << failures << " test checks failed\n";
    return 1;
  }
  std::cout << "all PCIe IDE verifier tests passed\n";
  return 0;
}
