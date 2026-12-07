// Minimal, dependency-free builder for LuaJIT 2.x bytecode test vectors.
// It encodes the same wire rules as the scanner (canonical ULEB128,
// ULEB128_33 knum words, LE/BE instruction words, inline KGC_CHILD bodies).

#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "ljbc_opcodes.hpp"

namespace ljbctest {

struct Writer {
  std::vector<uint8_t> data;

  void u8(uint8_t value) { data.push_back(value); }

  void bytes(const void* ptr, size_t count) {
    const auto* p = static_cast<const uint8_t*>(ptr);
    data.insert(data.end(), p, p + count);
  }

  void raw(const std::vector<uint8_t>& chunk) {
    data.insert(data.end(), chunk.begin(), chunk.end());
  }

  // Canonical minimal ULEB128.
  void uleb(uint64_t value) {
    do {
      uint8_t byte = static_cast<uint8_t>(value & 0x7Fu);
      value >>= 7;
      if (value != 0) byte |= 0x80u;
      data.push_back(byte);
    } while (value != 0);
  }

  void u32(uint32_t value, bool big_endian) {
    if (big_endian) {
      data.push_back(static_cast<uint8_t>(value >> 24));
      data.push_back(static_cast<uint8_t>(value >> 16));
      data.push_back(static_cast<uint8_t>(value >> 8));
      data.push_back(static_cast<uint8_t>(value));
    } else {
      data.push_back(static_cast<uint8_t>(value));
      data.push_back(static_cast<uint8_t>(value >> 8));
      data.push_back(static_cast<uint8_t>(value >> 16));
      data.push_back(static_cast<uint8_t>(value >> 24));
    }
  }

  std::vector<uint8_t> take() { return std::move(data); }
};

inline uint32_t op_id(const char* name) {
  return ljbcscan::detail::opcode_index(name);
}

// ABC word: A bits 8..15, C bits 16..23, B bits 24..31.
inline uint32_t abc(const char* op, uint32_t a, uint32_t b, uint32_t c) {
  return ljbcscan::detail::pack_abc(op_id(op), a, b, c);
}

// AD word: A bits 8..15, D bits 16..31.
inline uint32_t ad(const char* op, uint32_t a, uint32_t d) {
  return ljbcscan::detail::pack_ad(op_id(op), a, d);
}

// Stored D for a signed jump delta relative to pc+1.
inline uint32_t jump_d(int64_t delta) {
  return ljbcscan::detail::pack_jump_d(delta);
}

// KGC constant payloads (including the tag byte).
inline std::vector<uint8_t> kgc_string(const std::string& value) {
  Writer w;
  w.uleb(5u + static_cast<uint64_t>(value.size())); // BCDUMP_KGC_STR + len
  w.bytes(value.data(), value.size());
  return w.take();
}

inline std::vector<uint8_t> kgc_child(const std::vector<uint8_t>& child_body) {
  Writer w;
  w.u8(0); // BCDUMP_KGC_CHILD
  w.raw(child_body);
  return w.take();
}

inline std::vector<uint8_t> kgc_raw_tag(uint8_t tag,
                                        const std::vector<uint8_t>& payload) {
  Writer w;
  w.u8(tag);
  w.raw(payload);
  return w.take();
}

// Numeric constant encodings (ULEB128_33).
inline std::vector<uint8_t> knum_integer(int32_t value) {
  Writer w;
  // x = tag(0) | (lo32 << 1); canonical ULEB of the 33-bit quantity.
  w.uleb(static_cast<uint64_t>(static_cast<uint32_t>(value)) << 1);
  return w.take();
}

inline std::vector<uint8_t> knum_number(double value) {
  uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  uint32_t lo = static_cast<uint32_t>(bits);
  uint32_t hi = static_cast<uint32_t>(bits >> 32);
  Writer w;
  w.uleb((static_cast<uint64_t>(lo) << 1) | 1ull); // tag = 1 (double)
  w.uleb(hi);
  return w.take();
}

struct Proto {
  uint32_t numparams = 0;
  uint32_t framesize = 4;
  uint32_t sizeuv = 0;
  std::vector<uint32_t> insns;                 // logical host-order words
  std::vector<uint8_t> uv_table;                // sizeuv descriptor bytes
  std::vector<std::vector<uint8_t>> kgc;       // encoded KGC entries
  std::vector<std::vector<uint8_t>> kn;        // encoded knum entries
  bool with_debug_tail = false;                // emit minimal non-strip debug
  uint32_t firstline = 1;
  uint32_t numline = 0;

  std::vector<uint8_t> body(bool big_endian = false) const {
    Writer w;
    w.uleb(numparams);
    w.uleb(framesize);
    w.uleb(sizeuv);
    w.uleb(kgc.size());
    w.uleb(kn.size());
    w.uleb(insns.size());
    for (uint32_t word : insns) w.u32(word, big_endian);
    w.raw(uv_table);
    for (const auto& entry : kgc) w.raw(entry);
    for (const auto& entry : kn) w.raw(entry);
    if (with_debug_tail) {
      w.uleb(firstline);
      w.uleb(numline); // 0 => no line map
      w.uleb(0);       // local variable record count
      for (uint32_t i = 0; i < sizeuv; ++i) w.uleb(0); // empty uv names
    }
    return w.take();
  }
};

struct Chunk {
  uint8_t version = 2;
  uint8_t flags = 0x02; // BCDUMP_F_STRIP
  std::string chunkname = "=test";
  Proto root;

  std::vector<uint8_t> build(bool big_endian = false) const {
    Writer w;
    w.u8(0x1B);
    w.u8('L');
    w.u8('J');
    w.u8(version);
    w.u8(flags);
    if ((flags & 0x02u) == 0) {
      Writer name;
      name.uleb(chunkname.size());
      name.bytes(chunkname.data(), chunkname.size());
      w.raw(name.take());
    }
    w.raw(root.body(big_endian));
    return w.take();
  }
};

// Hand-assemble a raw byte stream from explicit sections (for malformed
// encodings that the structured builder cannot express).
inline std::vector<uint8_t> raw_chunk(uint8_t version, uint8_t flags,
                                      const std::vector<uint8_t>& proto_bytes) {
  Writer w;
  w.u8(0x1B);
  w.u8('L');
  w.u8('J');
  w.u8(version);
  w.u8(flags);
  w.raw(proto_bytes);
  return w.take();
}

} // namespace ljbctest
