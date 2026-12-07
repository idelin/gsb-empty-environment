#include "dukpt_aes/dukpt.hpp"

#include "dukpt_aes/aes.hpp"

#include <bitset>
#include <cstring>
#include <limits>
#include <utility>

namespace dukpt {

std::uint32_t hamming_weight(std::uint32_t value) {
  return static_cast<std::uint32_t>(std::bitset<32>(value).count());
}

void validate_transaction_counter(std::uint32_t counter, const CounterPolicy& policy) {
  if (counter == 0) {
    throw DukptError(ErrorCode::CounterZero, "DUKPT transaction counter must be nonzero");
  }
  const std::uint32_t weight = hamming_weight(counter);
  if (weight > policy.max_hamming_weight) {
    throw DukptError(
        ErrorCode::CounterHammingLimit,
        "DUKPT transaction counter has more than " +
            std::to_string(policy.max_hamming_weight) + " set bits (actual " +
            std::to_string(weight) + ")");
  }
}

std::size_t aes_key_byte_length(AesKeySize size) {
  switch (size) {
    case AesKeySize::Bits128: return 16;
    case AesKeySize::Bits192: return 24;
    case AesKeySize::Bits256: return 32;
  }
  throw DukptError(ErrorCode::UnsupportedAlgorithm, "unsupported AES key size");
}

std::uint16_t aes_key_bit_length(AesKeySize size) {
  return static_cast<std::uint16_t>(aes_key_byte_length(size) * 8);
}

AlgorithmIndicator algorithm_indicator(AesKeySize size) {
  switch (size) {
    case AesKeySize::Bits128: return AlgorithmIndicator::Aes128;
    case AesKeySize::Bits192: return AlgorithmIndicator::Aes192;
    case AesKeySize::Bits256: return AlgorithmIndicator::Aes256;
  }
  throw DukptError(ErrorCode::UnsupportedAlgorithm, "unsupported AES key size");
}

AesKeySize aes_key_size_from_bytes(std::size_t length) {
  if (length == 16) return AesKeySize::Bits128;
  if (length == 24) return AesKeySize::Bits192;
  if (length == 32) return AesKeySize::Bits256;
  throw DukptError(ErrorCode::InvalidKeyLength, "AES key must be 16, 24, or 32 bytes");
}

Ksn Ksn::parse(ByteView bytes) {
  if (bytes.size() != 12) {
    throw DukptError(ErrorCode::InvalidKsnLength,
                     "KSN must contain exactly 12 bytes (4 BDK ID + 4 Derivation ID + 4 Counter)");
  }

  Ksn ksn;
  ksn.bdk_id = load_be32(bytes.data());
  ksn.derivation_id = load_be32(bytes.data() + 4);
  ksn.counter = load_be32(bytes.data() + 8);
  ksn.raw.assign(bytes.data(), bytes.data() + bytes.size());
  return ksn;
}

Ksn Ksn::parse_hex(std::string_view hex) { return parse(hex_decode(hex)); }

Bytes Ksn::encode() const {
  Bytes result(12);
  store_be32(result.data(), bdk_id);
  store_be32(result.data() + 4, derivation_id);
  store_be32(result.data() + 8, counter);
  return result;
}

std::string Ksn::to_hex() const { return hex_encode(encode()); }

Bytes build_derivation_data(KeyUsage usage, AesKeySize derived_key_size,
                           const Ksn& ksn, std::uint32_t tree_counter) {
  Bytes data(16, 0);
  data[0] = 0x01;
  data[1] = 0x01;
  store_be16(data.data() + 2, static_cast<std::uint16_t>(usage));
  store_be16(data.data() + 4, static_cast<std::uint16_t>(algorithm_indicator(derived_key_size)));
  store_be16(data.data() + 6, aes_key_bit_length(derived_key_size));

  if (usage == KeyUsage::KeyDerivationInitial) {
    store_be32(data.data() + 8, ksn.bdk_id);
    store_be32(data.data() + 12, ksn.derivation_id);
  } else {
    store_be32(data.data() + 8, ksn.derivation_id);
    store_be32(data.data() + 12, tree_counter);
  }
  return data;
}

DukptAes::DukptAes(Bytes bdk, CounterPolicy policy)
    : bdk_(std::move(bdk)), bdk_size_(aes_key_size_from_bytes(bdk_.size())), policy_(policy) {}

DukptAes::DukptAes(ByteView bdk, CounterPolicy policy)
    : bdk_(bdk.data(), bdk.data() + bdk.size()),
      bdk_size_(aes_key_size_from_bytes(bdk_.size())),
      policy_(policy) {}

DukptAes::~DukptAes() { zeroize(bdk_); }

Bytes DukptAes::derive_key_material(const Bytes& derivation_key, AesKeySize output_size,
                                   const Bytes& derivation_data_template) const {
  if (derivation_data_template.size() != Aes::BLOCK_SIZE) {
    throw DukptError(ErrorCode::InvalidArgument, "derivation data must be 16 bytes");
  }
  if (derivation_key.size() != aes_key_byte_length(AesKeySize::Bits128) &&
      derivation_key.size() != aes_key_byte_length(AesKeySize::Bits192) &&
      derivation_key.size() != aes_key_byte_length(AesKeySize::Bits256)) {
    throw DukptError(ErrorCode::InvalidKeyLength, "DUKPT derivation key has an invalid AES length");
  }

  const std::uint16_t output_bits = aes_key_bit_length(output_size);
  const std::size_t block_count = (output_bits + 127) / 128;
  Bytes output(block_count * Aes::BLOCK_SIZE);
  Bytes block = derivation_data_template;
  Aes cipher{ByteView{derivation_key}};

  for (std::size_t block_index = 1; block_index <= block_count; ++block_index) {
    block[1] = static_cast<Byte>(block_index);
    cipher.encrypt_block(block.data(), output.data() + (block_index - 1) * Aes::BLOCK_SIZE);
  }

  output.resize(output_bits / 8);
  return output;
}

Bytes DukptAes::derive_initial_key(const Ksn& ksn) const {
  const Bytes derivation_data =
      build_derivation_data(KeyUsage::KeyDerivationInitial, bdk_size_, ksn, 0);
  return derive_key_material(bdk_, bdk_size_, derivation_data);
}

TreeTrace DukptAes::tree_from_initial(const Bytes& initial_key, const Ksn& ksn) const {
  validate_transaction_counter(ksn.counter, policy_);
  if (initial_key.size() != aes_key_byte_length(bdk_size_)) {
    throw DukptError(ErrorCode::InvalidKeyLength, "initial key size does not match BDK key size");
  }

  TreeTrace trace;
  trace.initial_key = initial_key;
  Bytes current_key = initial_key;
  std::uint32_t accumulated_counter = 0;

  for (std::uint32_t mask = 0x80000000U; mask != 0; mask >>= 1) {
    if ((ksn.counter & mask) == 0) continue;

    accumulated_counter |= mask;
    const Bytes derivation_data = build_derivation_data(
        KeyUsage::KeyDerivation, bdk_size_, ksn, accumulated_counter);
    current_key = derive_key_material(current_key, bdk_size_, derivation_data);
    trace.steps.push_back(TreeStep{mask, accumulated_counter, current_key});
  }

  if (trace.steps.empty()) {
    throw DukptError(ErrorCode::CounterZero, "counter produced no derivation tree steps");
  }
  return trace;
}

TreeTrace DukptAes::derive_tree_trace(const Ksn& ksn) const {
  return tree_from_initial(derive_initial_key(ksn), ksn);
}

Bytes DukptAes::derive_current_derivation_key(const Ksn& ksn) const {
  const TreeTrace trace = derive_tree_trace(ksn);
  return trace.steps.back().intermediate_key;
}

DerivedKey DukptAes::derive_working_key_from_initial(const Bytes& initial_key,
                                                    const Ksn& ksn, KeyUsage usage,
                                                    AesKeySize output_size) const {
  if (usage == KeyUsage::KeyDerivationInitial) {
    throw DukptError(ErrorCode::KeyPurposeMismatch,
                     "initial-key derivation usage cannot produce a transaction working key");
  }
  const TreeTrace trace = tree_from_initial(initial_key, ksn);
  const Bytes& current_derivation_key = trace.steps.back().intermediate_key;
  const Bytes derivation_data =
      build_derivation_data(usage, output_size, ksn, ksn.counter);

  DerivedKey result;
  result.material = derive_key_material(current_derivation_key, output_size, derivation_data);
  result.usage = usage;
  result.algorithm = algorithm_indicator(output_size);
  result.key_length_bits = aes_key_bit_length(output_size);
  return result;
}

DerivedKey DukptAes::derive_working_key(const Ksn& ksn, KeyUsage usage,
                                       AesKeySize output_size) const {
  return derive_working_key_from_initial(derive_initial_key(ksn), ksn, usage, output_size);
}

DerivedKey DukptAes::derive_working_key(const Ksn& ksn, KeyUsage usage) const {
  return derive_working_key(ksn, usage, bdk_size_);
}

std::optional<std::uint32_t> CounterTracker::last_counter(std::uint32_t bdk_id,
                                                          std::uint32_t derivation_id) const {
  const CounterKey key{bdk_id, derivation_id};
  const auto iterator = last_counters_.find(key);
  if (iterator == last_counters_.end()) return std::nullopt;
  return iterator->second;
}

void CounterTracker::check(const Ksn& ksn) const {
  validate_transaction_counter(ksn.counter);
  const CounterKey key{ksn.bdk_id, ksn.derivation_id};
  const auto iterator = last_counters_.find(key);
  if (iterator == last_counters_.end()) return;

  const std::uint32_t last = iterator->second;
  if (last == std::numeric_limits<std::uint32_t>::max()) {
    throw DukptError(ErrorCode::CounterExhausted,
                     "transaction counter space is exhausted for (BDK ID, Derivation ID)");
  }
  if (ksn.counter == last) {
    throw DukptError(ErrorCode::CounterReplay,
                     "replayed KSN/counter for (BDK ID, Derivation ID)");
  }
  if (ksn.counter <= last) {
    throw DukptError(ErrorCode::CounterOutOfOrder,
                     "transaction counter is not strictly increasing for (BDK ID, Derivation ID)");
  }
}

void CounterTracker::commit(const Ksn& ksn) {
  check(ksn);
  last_counters_[CounterKey{ksn.bdk_id, ksn.derivation_id}] = ksn.counter;
}

void CounterTracker::reset() { last_counters_.clear(); }

Bytes CounterTracker::serialize() const {
  Bytes result;
  result.reserve(8 + last_counters_.size() * 12);
  result.insert(result.end(), {'D', 'C', 'T', '1'});
  result.resize(8);
  store_be32(result.data() + 4, static_cast<std::uint32_t>(last_counters_.size()));

  for (const auto& entry : last_counters_) {
    const std::size_t offset = result.size();
    result.resize(offset + 12);
    store_be32(result.data() + offset, entry.first.bdk_id);
    store_be32(result.data() + offset + 4, entry.first.derivation_id);
    store_be32(result.data() + offset + 8, entry.second);
  }
  return result;
}

void CounterTracker::deserialize(ByteView data) {
  if (data.size() < 8 || std::memcmp(data.data(), "DCT1", 4) != 0) {
    throw DukptError(ErrorCode::InvalidArgument, "invalid persisted counter state magic/header");
  }

  const std::uint32_t count = load_be32(data.data() + 4);
  const std::size_t expected_size = 8 + static_cast<std::size_t>(count) * 12;
  if (data.size() != expected_size) {
    throw DukptError(ErrorCode::InvalidArgument, "persisted counter state length does not match entry count");
  }

  std::map<CounterKey, std::uint32_t> restored;
  std::size_t offset = 8;
  for (std::uint32_t i = 0; i < count; ++i) {
    const CounterKey key{load_be32(data.data() + offset),
                        load_be32(data.data() + offset + 4)};
    const std::uint32_t counter = load_be32(data.data() + offset + 8);
    if (counter == 0) {
      throw DukptError(ErrorCode::CounterZero, "persisted counter state contains zero");
    }
    restored.emplace(key, counter);
    offset += 12;
  }

  last_counters_ = std::move(restored);
}

std::uint32_t CounterIncrementer::next() {
  if (current_ == std::numeric_limits<std::uint32_t>::max()) {
    throw DukptError(ErrorCode::CounterExhausted,
                     "32-bit DUKPT transaction counter has reached its maximum value");
  }
  return ++current_;
}

}  // namespace dukpt
