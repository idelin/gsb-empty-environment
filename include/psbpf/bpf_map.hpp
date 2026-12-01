#pragma once

#include <cstdint>
#include <string>

namespace psbpf {

// Numeric values mirror the Linux BPF map type enum so the abstraction
// stays recognizable to agents familiar with the kernel ABI.
enum class BpfMapType : uint32_t {
  Unspecified = 0,
  Hash = 1,
  Array = 2,
  PerCpuHash = 5,
  PerCpuArray = 6,
  LpmTrie = 11,
  RingBuf = 27,
};

struct BpfMapInfo {
  BpfMapType type = BpfMapType::Unspecified;
  std::string name;
  uint32_t key_size = 0;
  uint32_t value_size = 0;
  uint32_t max_entries = 0;
  uint32_t flags = 0;
};

}  // namespace psbpf
