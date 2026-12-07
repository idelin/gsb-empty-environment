#pragma once

#include "dukpt_aes/bytes.hpp"
#include "dukpt_aes/error.hpp"

#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string_view>
#include <vector>

namespace dukpt {

enum class KeyUsage : std::uint16_t {
  KeyEncryption = 0x0002,
  PinEncryption = 0x1000,
  MacGeneration = 0x2000,
  MacVerification = 0x2001,
  MacBothWays = 0x2002,
  DataEncryption = 0x3000,
  DataDecryption = 0x3001,
  DataBothWays = 0x3002,
  KeyDerivation = 0x8000,
  KeyDerivationInitial = 0x8001
};

enum class AlgorithmIndicator : std::uint16_t {
  TwoKeyTdea = 0x0000,
  ThreeKeyTdea = 0x0001,
  Aes128 = 0x0002,
  Aes192 = 0x0003,
  Aes256 = 0x0004
};

enum class AesKeySize { Bits128, Bits192, Bits256 };

struct Ksn {
  std::uint32_t bdk_id = 0;
  std::uint32_t derivation_id = 0;
  std::uint32_t counter = 0;
  Bytes raw;

  static Ksn parse(ByteView bytes);
  static Ksn parse_hex(std::string_view hex);
  Bytes encode() const;
  std::string to_hex() const;
};

struct DerivedKey {
  Bytes material;
  KeyUsage usage = KeyUsage::KeyDerivation;
  AlgorithmIndicator algorithm = AlgorithmIndicator::Aes128;
  std::uint16_t key_length_bits = 128;
};

struct TreeStep {
  std::uint32_t mask = 0;
  std::uint32_t accumulated_counter = 0;
  Bytes intermediate_key;
};

struct TreeTrace {
  Bytes initial_key;
  std::vector<TreeStep> steps;
};

struct CounterPolicy {
  std::uint32_t max_hamming_weight = 16;
};

std::uint32_t hamming_weight(std::uint32_t value);
void validate_transaction_counter(std::uint32_t counter,
                                  const CounterPolicy& policy = CounterPolicy{});

std::size_t aes_key_byte_length(AesKeySize size);
std::uint16_t aes_key_bit_length(AesKeySize size);
AlgorithmIndicator algorithm_indicator(AesKeySize size);
AesKeySize aes_key_size_from_bytes(std::size_t length);

Bytes build_derivation_data(KeyUsage usage, AesKeySize derived_key_size,
                           const Ksn& ksn, std::uint32_t tree_counter);

class DukptAes {
 public:
  explicit DukptAes(Bytes bdk, CounterPolicy policy = CounterPolicy{});
  explicit DukptAes(ByteView bdk, CounterPolicy policy = CounterPolicy{});
  ~DukptAes();

  DukptAes(const DukptAes&) = default;
  DukptAes& operator=(const DukptAes&) = default;
  DukptAes(DukptAes&&) noexcept = default;
  DukptAes& operator=(DukptAes&&) noexcept = default;

  AesKeySize bdk_key_size() const noexcept { return bdk_size_; }
  const CounterPolicy& counter_policy() const noexcept { return policy_; }

  Bytes derive_initial_key(const Ksn& ksn) const;
  TreeTrace derive_tree_trace(const Ksn& ksn) const;
  Bytes derive_current_derivation_key(const Ksn& ksn) const;

  DerivedKey derive_working_key(const Ksn& ksn, KeyUsage usage,
                                AesKeySize output_size) const;
  DerivedKey derive_working_key(const Ksn& ksn, KeyUsage usage) const;
  DerivedKey derive_working_key_from_initial(const Bytes& initial_key,
                                             const Ksn& ksn, KeyUsage usage,
                                             AesKeySize output_size) const;

 private:
  Bytes derive_key_material(const Bytes& derivation_key, AesKeySize output_size,
                             const Bytes& derivation_data_template) const;
  TreeTrace tree_from_initial(const Bytes& initial_key, const Ksn& ksn) const;

  Bytes bdk_;
  AesKeySize bdk_size_;
  CounterPolicy policy_;
};

class CounterTracker {
 public:
  std::optional<std::uint32_t> last_counter(std::uint32_t bdk_id,
                                            std::uint32_t derivation_id) const;

  void check(const Ksn& ksn) const;
  void commit(const Ksn& ksn);
  void reset();
  Bytes serialize() const;
  void deserialize(ByteView data);

 private:
  struct CounterKey {
    std::uint32_t bdk_id;
    std::uint32_t derivation_id;

    bool operator<(const CounterKey& other) const noexcept {
      if (bdk_id != other.bdk_id) return bdk_id < other.bdk_id;
      return derivation_id < other.derivation_id;
    }
  };

  std::map<CounterKey, std::uint32_t> last_counters_;
};

class CounterIncrementer {
 public:
  explicit CounterIncrementer(std::uint32_t initial = 0) noexcept : current_(initial) {}

  std::uint32_t current() const noexcept { return current_; }
  bool exhausted() const noexcept { return current_ == std::numeric_limits<std::uint32_t>::max(); }

  std::uint32_t next();

 private:
  std::uint32_t current_;
};

}  // namespace dukpt
