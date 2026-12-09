#pragma once

#include <array>
#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace mseed_test {

using Bytes = std::vector<std::uint8_t>;

inline void put_u16(Bytes& out, std::size_t offset, std::uint16_t value, bool little) {
  if (little) {
    out[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    out[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
  } else {
    out[offset] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    out[offset + 1] = static_cast<std::uint8_t>(value & 0xFFU);
  }
}

inline void put_u32(Bytes& out, std::size_t offset, std::uint32_t value, bool little) {
  for (unsigned i = 0; i < 4U; ++i) {
    const unsigned shift = little ? 8U * i : 24U - 8U * i;
    out[offset + i] = static_cast<std::uint8_t>((value >> shift) & 0xFFU);
  }
}

inline void put_u64(Bytes& out, std::size_t offset, std::uint64_t value, bool little) {
  for (unsigned i = 0; i < 8U; ++i) {
    const unsigned shift = little ? 8U * i : 56U - 8U * i;
    out[offset + i] = static_cast<std::uint8_t>((value >> shift) & 0xFFU);
  }
}

inline std::uint8_t length_exponent(std::uint32_t length) {
  std::uint8_t exponent = 0;
  while ((1U << exponent) < length) {
    ++exponent;
  }
  return exponent;
}

inline void put_code(Bytes& out, std::size_t offset, std::size_t length,
                     const std::string& value) {
  std::fill(out.begin() + static_cast<std::ptrdiff_t>(offset),
            out.begin() + static_cast<std::ptrdiff_t>(offset + length),
            static_cast<std::uint8_t>(' '));
  const std::size_t copied = value.size() < length ? value.size() : length;
  std::memcpy(out.data() + offset, value.data(), copied);
}

struct RecordSpec {
  std::uint32_t length = 512;
  bool little = false;
  std::uint8_t encoding = 1;
  std::string network = "CN";
  std::string station = "TEST";
  std::string location = "";
  std::string channel = "BHZ";
  std::uint16_t year = 2026;
  std::uint16_t dayOfYear = 343;
  std::uint8_t hour = 12;
  std::uint8_t minute = 0;
  std::uint8_t second = 0;
  std::uint16_t tenthMilli = 0;
  std::uint16_t sampleCount = 0;
  std::int16_t rateFactor = 100;
  std::int16_t rateMultiplier = 1;
  std::uint8_t quality = 'D';
  bool addBlockette1001 = true;
  bool addBlockette100 = false;
  bool addBlockette500 = false;
  bool pointerChain = false;
  double blockette100Rate = 100.0;
  std::vector<std::int32_t> intSamples;
  std::vector<double> floatSamples;
};

inline void fill_fixed_header(Bytes& out, const RecordSpec& spec,
                              std::uint16_t first_offset, std::uint16_t data_offset,
                              std::uint8_t blockette_count) {
  std::memcpy(out.data(), "000001", 6);
  out[6] = spec.quality;
  out[7] = static_cast<std::uint8_t>(' ');
  put_code(out, 8, 5, spec.station);
  put_code(out, 13, 2, spec.location);
  put_code(out, 15, 3, spec.channel);
  put_code(out, 18, 2, spec.network);

  put_u16(out, 20, spec.year, spec.little);
  put_u16(out, 22, spec.dayOfYear, spec.little);
  out[24] = spec.hour;
  out[25] = spec.minute;
  out[26] = spec.second;
  out[27] = 0;
  put_u16(out, 28, spec.tenthMilli, spec.little);

  put_u16(out, 30, spec.sampleCount, spec.little);
  put_u16(out, 32, std::bit_cast<std::uint16_t>(spec.rateFactor), spec.little);
  put_u16(out, 34, std::bit_cast<std::uint16_t>(spec.rateMultiplier), spec.little);
  out[36] = 0;
  out[37] = 0;
  out[38] = 0;
  out[39] = blockette_count;
  put_u32(out, 40, 0, spec.little);
  put_u16(out, 44, data_offset, spec.little);
  put_u16(out, 46, first_offset, spec.little);
}

inline void write_chain(Bytes& out, const RecordSpec& spec,
                        std::uint16_t& data_offset, std::uint8_t& blockette_count) {
  const bool le = spec.little;
  const std::uint8_t exponent = length_exponent(spec.length);
  blockette_count = 1;
  data_offset = 64;

  put_u16(out, 48, 1000, le);
  if (spec.pointerChain) {
    std::uint16_t next = 0;
    if (spec.addBlockette1001) {
      next = 56;
    } else if (spec.addBlockette100) {
      next = 56;
    } else if (spec.addBlockette500) {
      next = 56;
    }
    put_u16(out, 50, next, le);
  } else {
    put_u16(out, 50, 8, le);
  }
  out[52] = spec.encoding;
  out[53] = spec.little ? 0U : 1U;
  out[54] = exponent;
  out[55] = 0;

  std::uint16_t cursor = 56;
  if (spec.addBlockette1001) {
    ++blockette_count;
    put_u16(out, cursor, 1001, le);
    if (spec.pointerChain) {
      std::uint16_t next = 0;
      if (spec.addBlockette100) {
        next = 64;
      } else if (spec.addBlockette500) {
        next = 64;
      }
      put_u16(out, cursor + 2, next, le);
    } else {
      put_u16(out, cursor + 2, 8, le);
    }
    out[cursor + 4] = 99;
    out[cursor + 5] = 0;
    out[cursor + 6] = 0;
    out[cursor + 7] = static_cast<std::uint8_t>((spec.length - 64U) / 64U);
    cursor += 8;
  }

  if (spec.addBlockette100) {
    ++blockette_count;
    put_u16(out, cursor, 100, le);
    if (spec.pointerChain) {
      put_u16(out, cursor + 2, 0, le);
    } else {
      put_u16(out, cursor + 2, 12, le);
    }
    put_u64(out, cursor + 4, std::bit_cast<std::uint64_t>(spec.blockette100Rate), le);
    cursor += 12;
    data_offset = cursor;
  }

  if (spec.addBlockette500) {
    ++blockette_count;
    put_u16(out, cursor, 500, le);
    if (spec.pointerChain) {
      put_u16(out, cursor + 2, 0, le);
    } else {
      put_u16(out, cursor + 2, 16, le);
    }
    for (std::size_t i = 4; i < 16; ++i) {
      out[cursor + i] = static_cast<std::uint8_t>(0xA0 + i);
    }
    cursor += 16;
    data_offset = cursor;
  }
}

inline Bytes build_fixed_record(const RecordSpec& spec) {
  RecordSpec effective = spec;
  Bytes out(effective.length, 0);
  std::uint16_t data_offset = 64;
  std::uint8_t blockette_count = 1;
  write_chain(out, effective, data_offset, blockette_count);

  if (effective.encoding == 1U) {
    effective.sampleCount = static_cast<std::uint16_t>(effective.intSamples.size());
    for (std::size_t i = 0; i < effective.intSamples.size(); ++i) {
      put_u16(out, data_offset + i * 2U,
              std::bit_cast<std::uint16_t>(static_cast<std::int16_t>(effective.intSamples[i])),
              effective.little);
    }
  } else if (effective.encoding == 3U) {
    effective.sampleCount = static_cast<std::uint16_t>(effective.intSamples.size());
    for (std::size_t i = 0; i < effective.intSamples.size(); ++i) {
      put_u32(out, data_offset + i * 4U,
              std::bit_cast<std::uint32_t>(effective.intSamples[i]), effective.little);
    }
  } else if (effective.encoding == 4U) {
    effective.sampleCount = static_cast<std::uint16_t>(effective.floatSamples.size());
    for (std::size_t i = 0; i < effective.floatSamples.size(); ++i) {
      const float value = static_cast<float>(effective.floatSamples[i]);
      put_u32(out, data_offset + i * 4U, std::bit_cast<std::uint32_t>(value),
              effective.little);
    }
  } else if (effective.encoding == 5U) {
    effective.sampleCount = static_cast<std::uint16_t>(effective.floatSamples.size());
    for (std::size_t i = 0; i < effective.floatSamples.size(); ++i) {
      put_u64(out, data_offset + i * 8U,
              std::bit_cast<std::uint64_t>(effective.floatSamples[i]), effective.little);
    }
  }

  fill_fixed_header(out, effective, 48, data_offset, blockette_count);
  return out;
}

struct SteimMode {
  std::uint8_t control_code;
  std::uint8_t subcode;
  unsigned bits;
  unsigned count;
};

inline std::vector<SteimMode> steim_modes(std::uint8_t encoding) {
  if (encoding == 6U) {
    return {
        {1, 0, 8, 4},
        {2, 0, 16, 2},
        {3, 0, 32, 1},
    };
  }
  return {
      {1, 0, 8, 4},
      {2, 1, 30, 1},
      {2, 2, 15, 2},
      {2, 3, 10, 3},
      {3, 0, 6, 5},
      {3, 1, 5, 6},
      {3, 2, 4, 7},
  };
}

inline std::uint32_t pack_signed_delta(std::int32_t value, unsigned bits) {
  if (bits == 32U) {
    return std::bit_cast<std::uint32_t>(value);
  }
  return static_cast<std::uint32_t>(value) & ((1U << bits) - 1U);
}

struct SteimRecord {
  Bytes bytes;
  std::vector<std::int32_t> expected;
  std::uint64_t ric_offset = 0;
};

inline SteimRecord build_steim_record(const RecordSpec& spec, int requested_groups = 96) {
  RecordSpec effective = spec;
  effective.encoding = spec.encoding == 7U ? 7U : 6U;
  effective.addBlockette100 = false;
  effective.addBlockette500 = false;
  effective.addBlockette1001 = true;

  const std::uint32_t frame_count = (effective.length - 64U) / 64U;
  const std::size_t capacity = 13U + static_cast<std::size_t>(frame_count - 1U) * 15U;
  int group_count = requested_groups < static_cast<int>(capacity)
                        ? requested_groups
                        : static_cast<int>(capacity);
  if (group_count < 1) {
    group_count = 1;
  }

  std::vector<std::array<std::uint32_t, 16>> frames(frame_count);
  std::vector<std::int32_t> expected;
  const std::int32_t first_sample = 123456789;
  std::uint32_t accumulator = std::bit_cast<std::uint32_t>(first_sample);
  expected.push_back(first_sample);

  const std::vector<SteimMode> modes = steim_modes(effective.encoding);
  int group_index = 0;

  auto consume_group = [&](std::array<std::uint32_t, 16>& words,
                           std::array<std::uint8_t, 16>& codes, unsigned word_index) {
    const SteimMode& mode = modes[static_cast<std::size_t>(group_index) % modes.size()];
    codes[word_index] = mode.control_code;
    std::uint32_t word = 0;
    if (effective.encoding == 7U && mode.control_code >= 2U) {
      word |= static_cast<std::uint32_t>(mode.subcode) << 30U;
    }
    for (unsigned k = 0; k < mode.count; ++k) {
      std::int32_t delta;
      if (mode.bits == 32U) {
        const std::uint32_t numerator =
            static_cast<std::uint32_t>(group_index * 37 + static_cast<int>(k) * 19);
        delta = static_cast<std::int32_t>(numerator % 200000U) - 100000;
      } else {
        const std::uint32_t span = 1U << (mode.bits - 1U);
        const std::uint32_t numerator =
            static_cast<std::uint32_t>(group_index) * 31U +
            static_cast<std::uint32_t>(k) * 17U;
        delta = static_cast<std::int32_t>(numerator % (2U * span)) -
                static_cast<std::int32_t>(span);
      }
      word |= pack_signed_delta(delta, mode.bits) << (mode.bits * k);
      accumulator += static_cast<std::uint32_t>(delta);
      expected.push_back(std::bit_cast<std::int32_t>(accumulator));
    }
    words[word_index] = word;
    ++group_index;
  };

  for (std::uint32_t frame = 0; frame < frame_count && group_index < group_count; ++frame) {
    std::array<std::uint32_t, 16> words{};
    std::array<std::uint8_t, 16> codes{};
    if (frame == 0U) {
      words[1] = std::bit_cast<std::uint32_t>(first_sample);
      codes[1] = 0;
      codes[15] = 0;
      for (unsigned w = 2; w <= 14 && group_index < group_count; ++w) {
        consume_group(words, codes, w);
      }
    } else {
      for (unsigned w = 1; w <= 15 && group_index < group_count; ++w) {
        consume_group(words, codes, w);
      }
    }
    std::uint32_t control = 0;
    for (unsigned w = 1; w <= 15; ++w) {
      control |= static_cast<std::uint32_t>(codes[w]) << (2U * (15U - w));
    }
    words[0] = control;
    frames[frame] = words;
  }

  frames[0][15] = accumulator;

  Bytes out(effective.length, 0);
  effective.sampleCount = static_cast<std::uint16_t>(expected.size());
  std::uint16_t data_offset = 64;
  std::uint8_t blockette_count = 2;
  write_chain(out, effective, data_offset, blockette_count);
  fill_fixed_header(out, effective, 48, data_offset, blockette_count);

  for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
    for (unsigned w = 0; w < 16U; ++w) {
      put_u32(out, data_offset + frame * 64U + w * 4U, frames[frame][w], effective.little);
    }
  }

  return SteimRecord{std::move(out), std::move(expected),
                     static_cast<std::uint64_t>(data_offset + 60U)};
}

inline Bytes make_bad_steim_subcode_record(bool code_two_invalid_zero) {
  RecordSpec spec;
  spec.length = 512;
  spec.encoding = 7;
  spec.little = false;
  spec.sampleCount = 2;
  Bytes out(spec.length, 0);
  std::uint16_t data_offset = 64;
  std::uint8_t count = 2;
  std::uint16_t dummy_data_offset = data_offset;
  write_chain(out, spec, dummy_data_offset, count);
  fill_fixed_header(out, spec, 48, data_offset, count);

  std::uint32_t control = code_two_invalid_zero ? (2U << 26U) : (3U << 26U);
  put_u32(out, data_offset, control, false);
  put_u32(out, data_offset + 4, 0, false);
  put_u32(out, data_offset + 60, 0, false);
  const std::size_t bad_word = data_offset + 8;
  if (code_two_invalid_zero) {
    put_u32(out, bad_word, 0x00000001U, false);
  } else {
    put_u32(out, bad_word, 0xC0000001U, false);
  }
  return out;
}

inline Bytes make_count_short_record() {
  RecordSpec spec;
  spec.length = 256;
  spec.encoding = 6;
  spec.little = false;
  spec.sampleCount = 100;
  Bytes out(spec.length, 0);
  std::uint16_t data_offset = 64;
  std::uint8_t count = 2;
  std::uint16_t chain_data_offset = data_offset;
  write_chain(out, spec, chain_data_offset, count);
  fill_fixed_header(out, spec, 48, data_offset, count);

  put_u32(out, data_offset, 3U << 26U, false);
  put_u32(out, data_offset + 4, 0, false);
  put_u32(out, data_offset + 8, 1, false);
  put_u32(out, data_offset + 60, 1, false);
  return out;
}

}  // namespace mseed_test
