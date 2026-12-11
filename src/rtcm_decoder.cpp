#include "rtcm/decoder.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <string_view>

namespace rtcm {
namespace {

constexpr double kLightMs = 299792.458;
constexpr std::uint32_t kCrc24qPolynomial = 0x1864CFB;

constexpr std::array<std::uint32_t, 256> make_crc_table() {
  std::array<std::uint32_t, 256> table{};
  for (std::uint32_t i = 0; i < 256; ++i) {
    std::uint32_t crc = i << 16U;
    for (int bit = 0; bit < 8; ++bit) {
      crc <<= 1U;
      if ((crc & 0x1000000U) != 0U) {
        crc ^= kCrc24qPolynomial;
      }
    }
    table[i] = crc & 0xFFFFFFU;
  }
  return table;
}

constexpr std::array<std::uint32_t, 256> kCrcTable = make_crc_table();

constexpr std::uint32_t crc_shift_zero(std::uint32_t crc) noexcept {
  return ((crc << 8U) & 0xFFFFFFU) ^ kCrcTable[crc >> 16U];
}

constexpr std::array<std::uint32_t, 3 * 256> make_crc_slice3() {
  std::array<std::uint32_t, 3 * 256> table{};
  for (std::uint32_t i = 0; i < 256; ++i) {
    const std::uint32_t low = kCrcTable[i];
    const std::uint32_t middle = crc_shift_zero(low);
    table[i] = crc_shift_zero(middle);
    table[256 + i] = middle;
    table[512 + i] = low;
  }
  return table;
}

constexpr std::array<std::uint32_t, 3 * 256> kCrcSlice3 =
    make_crc_slice3();

constexpr std::uint64_t bit_mask(unsigned bits) noexcept {
  return bits == 64 ? std::numeric_limits<std::uint64_t>::max()
                    : ((std::uint64_t{1} << bits) - 1U);
}

std::uint64_t read_bits_unchecked(const std::uint8_t* data,
                                  std::uint32_t bit_position,
                                  unsigned count) noexcept {
  const std::uint32_t byte_index = bit_position >> 3U;
  const unsigned offset = bit_position & 7U;
  std::uint64_t word = 0;
  std::memcpy(&word, data + byte_index, sizeof(word));
  if constexpr (std::endian::native == std::endian::little) {
    word = __builtin_bswap64(word);
  }
  const unsigned used = offset + count;
  if (used <= 64U) {
    return (word >> (64U - used)) & bit_mask(count);
  }

  std::uint64_t next = 0;
  std::memcpy(&next, data + byte_index + 8U, sizeof(next));
  if constexpr (std::endian::native == std::endian::little) {
    next = __builtin_bswap64(next);
  }
  return ((word << offset) | (next >> (64U - offset))) & bit_mask(count);
}

std::int64_t sign_extend(std::uint64_t value, unsigned bits) noexcept {
  const std::uint64_t sign = std::uint64_t{1} << (bits - 1U);
  if ((value & sign) == 0U) {
    return static_cast<std::int64_t>(value);
  }
  return static_cast<std::int64_t>(value) -
         static_cast<std::int64_t>(std::uint64_t{1} << bits);
}

bool is_fine_invalid(std::int32_t raw, unsigned bits) noexcept {
  return raw == -static_cast<std::int32_t>(std::uint32_t{1} << (bits - 1U));
}

struct BitCursor {
  const std::uint8_t* data = nullptr;
  std::uint32_t bit_count = 0;
  std::uint32_t position = 0;
  const char* failed_field = nullptr;
  std::uint32_t failed_position = 0;
  std::uint32_t failed_required = 0;

  bool has(unsigned bits) noexcept {
    const std::uint32_t available =
        position <= bit_count ? bit_count - position : 0U;
    if (bits <= available) {
      return true;
    }
    failed_field = "unknown";
    failed_position = position;
    failed_required = bits;
    return false;
  }

  bool fail(const char* field, unsigned bits) noexcept {
    failed_field = field;
    failed_position = position;
    failed_required = bits;
    return false;
  }

  bool get(const char* field, unsigned bits, std::uint64_t& value) noexcept {
    if (!has(bits)) {
      failed_field = field;
      return false;
    }
    value = read_bits_unchecked(data, position, bits);
    position += bits;
    return true;
  }

  bool get_u8(const char* field, unsigned bits, std::uint8_t& value) noexcept {
    std::uint64_t raw = 0;
    if (!get(field, bits, raw)) {
      return false;
    }
    value = static_cast<std::uint8_t>(raw);
    return true;
  }

  bool get_u16(const char* field, unsigned bits, std::uint16_t& value) noexcept {
    std::uint64_t raw = 0;
    if (!get(field, bits, raw)) {
      return false;
    }
    value = static_cast<std::uint16_t>(raw);
    return true;
  }

  bool get_u32(const char* field, unsigned bits, std::uint32_t& value) noexcept {
    std::uint64_t raw = 0;
    if (!get(field, bits, raw)) {
      return false;
    }
    value = static_cast<std::uint32_t>(raw);
    return true;
  }

  bool get_unsigned_into_i32(const char* field, unsigned bits,
                             std::int32_t& value) noexcept {
    std::uint64_t raw = 0;
    if (!get(field, bits, raw)) {
      return false;
    }
    value = static_cast<std::int32_t>(raw);
    return true;
  }

  bool get_u64(const char* field, unsigned bits, std::uint64_t& value) noexcept {
    return get(field, bits, value);
  }

  bool get_i8(const char* field, unsigned bits, std::int8_t& value) noexcept {
    std::uint64_t raw = 0;
    if (!get(field, bits, raw)) {
      return false;
    }
    value = static_cast<std::int8_t>(sign_extend(raw, bits));
    return true;
  }

  bool get_i16(const char* field, unsigned bits, std::int16_t& value) noexcept {
    std::uint64_t raw = 0;
    if (!get(field, bits, raw)) {
      return false;
    }
    value = static_cast<std::int16_t>(sign_extend(raw, bits));
    return true;
  }

  bool get_i32(const char* field, unsigned bits, std::int32_t& value) noexcept {
    std::uint64_t raw = 0;
    if (!get(field, bits, raw)) {
      return false;
    }
    value = static_cast<std::int32_t>(sign_extend(raw, bits));
    return true;
  }

  bool get_i64(const char* field, unsigned bits, std::int64_t& value) noexcept {
    std::uint64_t raw = 0;
    if (!get(field, bits, raw)) {
      return false;
    }
    value = sign_extend(raw, bits);
    return true;
  }
};

std::uint32_t required_for_field(std::string_view field) noexcept {
  if (field.find("message number") != std::string_view::npos) {
    return 12;
  }
  if (field.find("reference station id") != std::string_view::npos) {
    return 12;
  }
  if (field.find("ITRF") != std::string_view::npos) {
    return 6;
  }
  if (field.find("ECEF") != std::string_view::npos) {
    return 38;
  }
  if (field.find("antenna height") != std::string_view::npos) {
    return 16;
  }
  if (field.find("GPS epoch") != std::string_view::npos) {
    return 30;
  }
  if (field.find("GLONASS epoch") != std::string_view::npos) {
    return 27;
  }
  if (field.find("number of") != std::string_view::npos) {
    return 5;
  }
  if (field.find("smoothing interval") != std::string_view::npos) {
    return 3;
  }
  if (field.find("satellite id") != std::string_view::npos) {
    return 6;
  }
  if (field.find("frequency channel") != std::string_view::npos) {
    return 5;
  }
  if (field.find("L2 code indicator") != std::string_view::npos) {
    return 2;
  }
  if (field.find("L1 pseudorange") != std::string_view::npos) {
    return field.find("GLONASS") != std::string_view::npos ? 25U : 24U;
  }
  if (field.find("L2 pseudorange difference") != std::string_view::npos) {
    return 14;
  }
  if (field.find("phase range") != std::string_view::npos) {
    return 20;
  }
  if (field.find("lock time") != std::string_view::npos) {
    return 7;
  }
  if (field.find("ambiguity") != std::string_view::npos) {
    return field.find("GPS") != std::string_view::npos ? 8U : 7U;
  }
  if (field.find("CNR") != std::string_view::npos) {
    return 8;
  }
  return 1;
}

Constellation constellation_from_msm(std::uint16_t message_number) noexcept {
  switch (message_number / 10U) {
    case 107:
      return Constellation::Gps;
    case 108:
      return Constellation::Glonass;
    case 109:
      return Constellation::Galileo;
    case 110:
      return Constellation::Sbas;
    case 111:
      return Constellation::Qzss;
    case 112:
      return Constellation::BeiDou;
    case 113:
      return Constellation::NavIc;
    default:
      return Constellation::Unknown;
  }
}

bool is_msm4_or_7(std::uint16_t message_number) noexcept {
  if (message_number < 1074U || message_number > 1137U) {
    return false;
  }
  const std::uint16_t family = message_number / 10U;
  const std::uint16_t kind = message_number % 10U;
  return family >= 107U && family <= 113U && kind >= 4U && kind <= 7U;
}

template <std::size_t N>
bool fill_station(const std::uint8_t* payload, std::uint32_t bits,
                  std::uint16_t message_number, StationCoordinates& station,
                  const char*& failed_field, std::uint32_t& failed_bit) {
  BitCursor cursor{payload, bits};
  std::uint64_t raw = 0;

  if (!cursor.get("DF002 message number", 12, raw) ||
      !cursor.get("DF003 reference station id", 12, raw)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  station.station_id = static_cast<std::uint16_t>(raw);
  if (!cursor.get_u8("DF021 ITRF realization year", 6,
                     station.itrf_realization_year)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  std::uint64_t indicators = 0;
  if (!cursor.get("DF022 GPS indicator", 1, indicators)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  station.gps_indicator = indicators != 0;
  if (!cursor.get("DF023 GLONASS indicator", 1, indicators)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  station.glonass_indicator = indicators != 0;
  if (!cursor.get("DF024 Galileo indicator", 1, indicators)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  station.galileo_indicator = indicators != 0;
  if (!cursor.get("DF141 reference station indicator", 1, indicators)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  station.reference_station_indicator = indicators != 0;
  if (!cursor.get_i64("DF025 ECEF-X", 38, station.ecef_x_raw)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  if (!cursor.get("DF142 single receiver oscillator indicator", 1, indicators)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  station.single_receiver_oscillator = indicators != 0;
  if (!cursor.get_i64("DF026 ECEF-Y", 38, station.ecef_y_raw)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  if (!cursor.get_i64("DF027 ECEF-Z", 38, station.ecef_z_raw)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  if constexpr (N > 149) {
    if (!cursor.get_u16("DF028 antenna height", 16,
                        station.antenna_height_raw)) {
      failed_field = cursor.failed_field;
      failed_bit = cursor.failed_position;
      return false;
    }
    station.has_antenna_height = true;
  }

  station.message_number = message_number;
  station.ecef_x_m = static_cast<double>(station.ecef_x_raw) * 0.0001;
  station.ecef_y_m = static_cast<double>(station.ecef_y_raw) * 0.0001;
  station.ecef_z_m = static_cast<double>(station.ecef_z_raw) * 0.0001;
  station.antenna_height_m =
      static_cast<double>(station.antenna_height_raw) * 0.0001;
  return true;
}

bool decode_1004(const std::uint8_t* payload, std::uint32_t bits,
                 LegacyObservations& observations, const char*& failed_field,
                 std::uint32_t& failed_bit) {
  BitCursor cursor{payload, bits};
  std::uint64_t raw = 0;

  if (!cursor.get("DF002 message number", 12, raw) ||
      !cursor.get_u16("DF003 reference station id", 12,
                      observations.station_id) ||
      !cursor.get_u32("DF004 GPS epoch time", 30, observations.epoch_raw)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  if (!cursor.get("DF005 synchronous GNSS flag", 1, raw)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  observations.synchronous_gnss = raw != 0;
  if (!cursor.get_u8("DF006 number of GPS satellites", 5,
                     observations.satellite_count)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  if (!cursor.get("DF407 divergence-free smoothing indicator", 1, raw)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  observations.divergence_free_smoothing = raw != 0;
  if (!cursor.get_u8("DF408 smoothing interval", 3,
                     observations.smoothing_interval)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  if (observations.satellite_count > kMaxLegacySatellites) {
    failed_field = "DF006 number of GPS satellites";
    failed_bit = 55;
    return false;
  }

  observations.message_number = 1004;
  observations.glonass = false;
  for (std::uint8_t i = 0; i < observations.satellite_count; ++i) {
    LegacyObservation& sat = observations.satellites[i];
    if (!cursor.get_u8("DF009 GPS satellite id", 6, sat.satellite_id) ||
        !cursor.get_u8("DF010 GPS L1 code indicator", 1,
                       sat.l1_code_indicator) ||
        !cursor.get_u32("DF011 GPS L1 pseudorange", 24,
                        sat.l1_pseudorange_raw) ||
        !cursor.get_i32("DF012 GPS L1 phase range minus pseudorange", 20,
                        sat.l1_phase_range_delta_raw) ||
        !cursor.get_u8("DF013 GPS L1 lock time indicator", 7,
                       sat.l1_lock_time_indicator) ||
        !cursor.get_u8("DF014 GPS L1 pseudorange ambiguity", 8,
                       sat.l1_pseudorange_ambiguity) ||
        !cursor.get_u8("DF015 GPS L1 CNR", 8, sat.l1_cnr_raw) ||
        !cursor.get_u8("DF016 GPS L2 code indicator", 2,
                       sat.l2_code_indicator) ||
        !cursor.get_unsigned_into_i32(
            "DF017 GPS L2 pseudorange difference", 14,
            sat.l2_pseudorange_delta_raw) ||
        !cursor.get_i32("DF018 GPS L2 phase range minus pseudorange", 20,
                        sat.l2_phase_range_delta_raw) ||
        !cursor.get_u8("DF019 GPS L2 lock time indicator", 7,
                       sat.l2_lock_time_indicator) ||
        !cursor.get_u8("DF020 GPS L2 pseudorange ambiguity", 8,
                       sat.l2_pseudorange_ambiguity) ||
        !cursor.get_u8("DF021 GPS L2 CNR", 8, sat.l2_cnr_raw)) {
      failed_field = cursor.failed_field;
      failed_bit = cursor.failed_position;
      return false;
    }
    sat.l1_pseudorange_m = sat.l1_pseudorange_raw * 0.02;
    sat.l1_phase_range_delta_m = sat.l1_phase_range_delta_raw * 0.0001;
    sat.l2_pseudorange_delta_m = sat.l2_pseudorange_delta_raw * 0.02;
    sat.l2_phase_range_delta_m = sat.l2_phase_range_delta_raw * 0.0001;
    sat.l1_cnr_db_hz = sat.l1_cnr_raw;
    sat.l2_cnr_db_hz = sat.l2_cnr_raw;
  }
  return true;
}

bool decode_1012(const std::uint8_t* payload, std::uint32_t bits,
                 LegacyObservations& observations, const char*& failed_field,
                 std::uint32_t& failed_bit) {
  BitCursor cursor{payload, bits};
  std::uint64_t raw = 0;

  if (!cursor.get("DF002 message number", 12, raw) ||
      !cursor.get_u16("DF003 reference station id", 12,
                      observations.station_id) ||
      !cursor.get_u32("DF034 GLONASS epoch time", 27, observations.epoch_raw)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  if (!cursor.get("DF005 synchronous GNSS flag", 1, raw)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  observations.synchronous_gnss = raw != 0;
  if (!cursor.get_u8("DF006 number of GLONASS satellites", 5,
                     observations.satellite_count)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  if (!cursor.get("DF407 divergence-free smoothing indicator", 1, raw)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  observations.divergence_free_smoothing = raw != 0;
  if (!cursor.get_u8("DF408 smoothing interval", 3,
                     observations.smoothing_interval)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    return false;
  }
  if (observations.satellite_count > kMaxLegacySatellites) {
    failed_field = "DF006 number of GLONASS satellites";
    failed_bit = 55;
    return false;
  }

  observations.message_number = 1012;
  observations.glonass = true;
  for (std::uint8_t i = 0; i < observations.satellite_count; ++i) {
    LegacyObservation& sat = observations.satellites[i];
    if (!cursor.get_u8("DF009 GLONASS satellite id", 6, sat.satellite_id) ||
        !cursor.get_u8("DF010 GLONASS L1 code indicator", 1,
                       sat.l1_code_indicator) ||
        !cursor.get_u8("DF011 GLONASS frequency channel", 5,
                       sat.frequency_channel) ||
        !cursor.get_u32("DF041 GLONASS L1 pseudorange", 25,
                        sat.l1_pseudorange_raw) ||
        !cursor.get_i32("DF042 GLONASS L1 phase range minus pseudorange", 20,
                        sat.l1_phase_range_delta_raw) ||
        !cursor.get_u8("DF043 GLONASS L1 lock time indicator", 7,
                       sat.l1_lock_time_indicator) ||
        !cursor.get_u8("DF044 GLONASS L1 pseudorange ambiguity", 7,
                       sat.l1_pseudorange_ambiguity) ||
        !cursor.get_u8("DF045 GLONASS L1 CNR", 8, sat.l1_cnr_raw) ||
        !cursor.get_u8("DF046 GLONASS L2 code indicator", 2,
                       sat.l2_code_indicator) ||
        !cursor.get_unsigned_into_i32(
            "DF047 GLONASS L2 pseudorange difference", 14,
            sat.l2_pseudorange_delta_raw) ||
        !cursor.get_i32("DF048 GLONASS L2 phase range minus pseudorange", 20,
                        sat.l2_phase_range_delta_raw) ||
        !cursor.get_u8("DF049 GLONASS L2 lock time indicator", 7,
                       sat.l2_lock_time_indicator) ||
        !cursor.get_u8("DF050 GLONASS L2 pseudorange ambiguity", 7,
                       sat.l2_pseudorange_ambiguity) ||
        !cursor.get_u8("DF051 GLONASS L2 CNR", 8, sat.l2_cnr_raw)) {
      failed_field = cursor.failed_field;
      failed_bit = cursor.failed_position;
      return false;
    }
    sat.l1_pseudorange_m = sat.l1_pseudorange_raw * 0.02;
    sat.l1_phase_range_delta_m = sat.l1_phase_range_delta_raw * 0.0005;
    sat.l2_pseudorange_delta_m = sat.l2_pseudorange_delta_raw * 0.02;
    sat.l2_phase_range_delta_m = sat.l2_phase_range_delta_raw * 0.0005;
    sat.l1_cnr_db_hz = sat.l1_cnr_raw;
    sat.l2_cnr_db_hz = sat.l2_cnr_raw;
  }
  return true;
}

struct MsmCellRef {
  std::uint8_t satellite_index = 0;
  std::uint8_t signal_index = 0;
  std::uint8_t signal_id = 0;
};

struct MsmCellRaw {
  std::int32_t fine_pseudorange = 0;
  std::int32_t fine_phase_range = 0;
  std::uint16_t lock_time = 0;
  bool half_cycle_ambiguity = false;
  std::uint16_t cnr = 0;
  std::int16_t fine_phase_rate = 0;
};

bool decode_msm(const std::uint8_t* payload, std::uint32_t bits,
                std::uint16_t message_number, MsmObservations& msm,
                const char*& failed_field, std::uint32_t& failed_bit,
                std::uint32_t& failed_required, bool& reserved_error) {
  BitCursor cursor{payload, bits};
  std::uint64_t raw = 0;

  if (!cursor.get("DF002 message number", 12, raw) ||
      !cursor.get_u16("DF003 reference station id", 12, msm.station_id) ||
      !cursor.get_u32("DF004 GNSS epoch time", 30, msm.epoch_raw)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    failed_required = cursor.failed_required;
    return false;
  }
  if (!cursor.get("DF005 multiple message bit", 1, raw)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    failed_required = cursor.failed_required;
    return false;
  }
  msm.multiple_message = raw != 0;
  if (!cursor.get_u8("DF006 IODS", 3, msm.iods)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    failed_required = cursor.failed_required;
    return false;
  }
  if (!cursor.get("DF001 reserved", 7, raw)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    failed_required = cursor.failed_required;
    return false;
  }
  if (raw != 0) {
    failed_field = "DF001 reserved";
    failed_bit = 58;
    failed_required = 7;
    reserved_error = true;
    return false;
  }
  if (!cursor.get_u8("DF008 clock steering indicator", 2,
                     msm.clock_steering) ||
      !cursor.get_u8("DF009 external clock indicator", 2,
                     msm.external_clock)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    failed_required = cursor.failed_required;
    return false;
  }
  if (!cursor.get("DF010 divergence-free smoothing indicator", 1, raw)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    failed_required = cursor.failed_required;
    return false;
  }
  msm.divergence_free_smoothing = raw != 0;
  if (!cursor.get_u8("DF011 smoothing interval", 3,
                     msm.smoothing_interval)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    failed_required = cursor.failed_required;
    return false;
  }
  if (!cursor.get_u64("DF394 satellite mask", 64, msm.satellite_mask) ||
      !cursor.get_u32("DF395 signal mask", 32, msm.signal_mask)) {
    failed_field = cursor.failed_field;
    failed_bit = cursor.failed_position;
    failed_required = cursor.failed_required;
    return false;
  }

  msm.message_number = message_number;
  msm.constellation = constellation_from_msm(message_number);
  msm.msm_type = static_cast<std::uint8_t>(message_number % 10U);
  msm.satellite_count =
      static_cast<std::uint8_t>(std::popcount(msm.satellite_mask));
  msm.signal_count =
      static_cast<std::uint8_t>(std::popcount(msm.signal_mask));

  std::array<std::uint8_t, kMaxMsmSatellites> sat_ids{};
  std::uint8_t sat_count = 0;
  for (unsigned i = 0; i < 64; ++i) {
    if ((msm.satellite_mask & (std::uint64_t{1} << (63U - i))) != 0U) {
      sat_ids[sat_count] = static_cast<std::uint8_t>(i + 1U);
      ++sat_count;
    }
  }
  std::array<std::uint8_t, 32> signal_ids{};
  std::uint8_t signal_count = 0;
  for (unsigned i = 0; i < 32; ++i) {
    if ((msm.signal_mask & (std::uint32_t{1} << (31U - i))) != 0U) {
      signal_ids[signal_count] = static_cast<std::uint8_t>(i + 1U);
      ++signal_count;
    }
  }

  const std::uint32_t potential_cells = 169U;
  const std::uint32_t cell_mask_bits =
      static_cast<std::uint32_t>(sat_count) * signal_count;
  if (cell_mask_bits > kMaxMsmCells) {
    failed_field = "DF396 cell mask: Nsat*Nsig exceeds 64";
    failed_bit = potential_cells;
    failed_required = cell_mask_bits;
    return false;
  }

  std::array<MsmCellRef, kMaxMsmCells> cell_refs{};
  std::uint8_t cell_count = 0;
  for (std::uint8_t si = 0; si < sat_count; ++si) {
    for (std::uint8_t sj = 0; sj < signal_count; ++sj) {
      std::uint64_t selected = 0;
      if (!cursor.get("DF396 cell mask", 1, selected)) {
        failed_field = cursor.failed_field;
        failed_bit = cursor.failed_position;
        failed_required = cursor.failed_required;
        return false;
      }
      msm.cell_mask = (msm.cell_mask << 1U) |
                      static_cast<std::uint64_t>(selected);
      ++msm.cell_mask_width;
      if (selected != 0U) {
        cell_refs[cell_count] = MsmCellRef{
            si, sj, signal_ids[sj]};
        ++cell_count;
      }
    }
  }
  msm.cell_count = cell_count;

  for (std::uint8_t si = 0; si < sat_count; ++si) {
    MsmSatellite& sat = msm.satellites[si];
    sat.satellite_id = sat_ids[si];
    sat.mask_bit = sat.satellite_id;
    if (!cursor.get_u8("DF397 rough range integer", 8,
                       sat.rough_range_integer_raw)) {
      failed_field = cursor.failed_field;
      failed_bit = cursor.failed_position;
      failed_required = cursor.failed_required;
      return false;
    }
  }
  if (msm.msm_type == 5 || msm.msm_type == 7) {
    for (std::uint8_t si = 0; si < sat_count; ++si) {
      MsmSatellite& sat = msm.satellites[si];
      if (!cursor.get_u8("DF398 extended satellite info", 4,
                         sat.extended_info_raw)) {
        failed_field = cursor.failed_field;
        failed_bit = cursor.failed_position;
        failed_required = cursor.failed_required;
        return false;
      }
    }
  }
  for (std::uint8_t si = 0; si < sat_count; ++si) {
    MsmSatellite& sat = msm.satellites[si];
    if (!cursor.get_u16("DF398 rough range modulo", 10,
                        sat.rough_range_modulo_raw)) {
      failed_field = cursor.failed_field;
      failed_bit = cursor.failed_position;
      failed_required = cursor.failed_required;
      return false;
    }
  }
  if (msm.msm_type == 5 || msm.msm_type == 7) {
    for (std::uint8_t si = 0; si < sat_count; ++si) {
      MsmSatellite& sat = msm.satellites[si];
      if (!cursor.get_i16("DF399 rough phase range rate", 14,
                          sat.rough_phase_rate_raw)) {
        failed_field = cursor.failed_field;
        failed_bit = cursor.failed_position;
        failed_required = cursor.failed_required;
        return false;
      }
    }
  }
  for (std::uint8_t si = 0; si < sat_count; ++si) {
    MsmSatellite& sat = msm.satellites[si];
    sat.rough_range_ms =
        static_cast<double>(sat.rough_range_integer_raw) +
        static_cast<double>(sat.rough_range_modulo_raw) / 1024.0;
    sat.rough_phase_rate_m_s =
        static_cast<double>(sat.rough_phase_rate_raw) * (1.0 / 1024.0);
  }

  std::array<MsmCellRaw, kMaxMsmCells> raw_cells{};
  const bool extended = msm.msm_type == 6 || msm.msm_type == 7;
  const bool has_rate = msm.msm_type == 5 || msm.msm_type == 7;
  const unsigned fine_pr_bits = extended ? 20 : 15;
  const unsigned fine_phase_bits = extended ? 24 : 22;
  const unsigned lock_bits = extended ? 10 : 4;
  const unsigned cnr_bits = extended ? 10 : 6;

  for (std::uint8_t ci = 0; ci < cell_count; ++ci) {
    if (!cursor.get_i32("DF400/DF405 fine pseudorange", fine_pr_bits,
                        raw_cells[ci].fine_pseudorange)) {
      failed_field = cursor.failed_field;
      failed_bit = cursor.failed_position;
      failed_required = cursor.failed_required;
      return false;
    }
  }
  for (std::uint8_t ci = 0; ci < cell_count; ++ci) {
    if (!cursor.get_i32("DF401/DF406 fine phase range", fine_phase_bits,
                        raw_cells[ci].fine_phase_range)) {
      failed_field = cursor.failed_field;
      failed_bit = cursor.failed_position;
      failed_required = cursor.failed_required;
      return false;
    }
  }
  for (std::uint8_t ci = 0; ci < cell_count; ++ci) {
    if (!cursor.get_u16("DF402/DF407 lock time indicator", lock_bits,
                        raw_cells[ci].lock_time)) {
      failed_field = cursor.failed_field;
      failed_bit = cursor.failed_position;
      failed_required = cursor.failed_required;
      return false;
    }
  }
  for (std::uint8_t ci = 0; ci < cell_count; ++ci) {
    std::uint64_t selected = 0;
    if (!cursor.get("DF420 half-cycle ambiguity indicator", 1, selected)) {
      failed_field = cursor.failed_field;
      failed_bit = cursor.failed_position;
      failed_required = cursor.failed_required;
      return false;
    }
    raw_cells[ci].half_cycle_ambiguity = selected != 0;
  }
  for (std::uint8_t ci = 0; ci < cell_count; ++ci) {
    if (!cursor.get_u16("DF403/DF408 CNR", cnr_bits,
                        raw_cells[ci].cnr)) {
      failed_field = cursor.failed_field;
      failed_bit = cursor.failed_position;
      failed_required = cursor.failed_required;
      return false;
    }
  }
  if (has_rate) {
    for (std::uint8_t ci = 0; ci < cell_count; ++ci) {
      if (!cursor.get_i16("DF404 fine phase range rate", 15,
                          raw_cells[ci].fine_phase_rate)) {
        failed_field = cursor.failed_field;
        failed_bit = cursor.failed_position;
        failed_required = cursor.failed_required;
        return false;
      }
    }
  }

  for (std::uint8_t ci = 0; ci < cell_count; ++ci) {
    const MsmCellRef ref = cell_refs[ci];
    const MsmSatellite& sat = msm.satellites[ref.satellite_index];
    const MsmCellRaw& raw_cell = raw_cells[ci];
    MsmCell& cell = msm.cells[ci];
    cell.satellite_index = ref.satellite_index;
    cell.satellite_id = sat.satellite_id;
    cell.signal_id = ref.signal_id;
    cell.cell_index = ci;
    cell.fine_pseudorange_raw = raw_cell.fine_pseudorange;
    cell.fine_phase_range_raw = raw_cell.fine_phase_range;
    cell.lock_time_indicator_raw = raw_cell.lock_time;
    cell.half_cycle_ambiguity = raw_cell.half_cycle_ambiguity;
    cell.cnr_raw = raw_cell.cnr;
    cell.fine_phase_rate_raw = raw_cell.fine_phase_rate;

    const bool rough_valid = sat.rough_range_integer_raw != 255;
    const bool fine_pr_valid =
        !is_fine_invalid(raw_cell.fine_pseudorange, fine_pr_bits);
    const bool fine_phase_valid =
        !is_fine_invalid(raw_cell.fine_phase_range, fine_phase_bits);
    cell.pseudorange_valid = rough_valid && fine_pr_valid;
    cell.phase_valid = rough_valid && fine_phase_valid;
    if (cell.pseudorange_valid) {
      const double fine_ms =
          static_cast<double>(raw_cell.fine_pseudorange) *
          (extended ? std::ldexp(1.0, -29) : std::ldexp(1.0, -24));
      cell.pseudorange_m = (sat.rough_range_ms + fine_ms) * kLightMs;
    }
    if (cell.phase_valid) {
      const double fine_ms =
          static_cast<double>(raw_cell.fine_phase_range) *
          (extended ? std::ldexp(1.0, -31) : std::ldexp(1.0, -29));
      cell.phase_range_m = (sat.rough_range_ms + fine_ms) * kLightMs;
    }

    cell.cnr_db_hz =
        extended ? static_cast<double>(raw_cell.cnr) / 16.0
                 : static_cast<double>(raw_cell.cnr);
    cell.phase_rate_valid =
        has_rate && raw_cell.fine_phase_rate != -16384 &&
        sat.rough_phase_rate_raw != -8192;
    if (cell.phase_rate_valid) {
      cell.phase_rate_m_s =
          sat.rough_phase_rate_m_s +
          static_cast<double>(raw_cell.fine_phase_rate) * (1.0 / 1024.0);
    }
  }
  return true;
}

}  // namespace

std::uint32_t crc24q(std::span<const std::uint8_t> bytes) noexcept {
  std::uint32_t crc = 0;
  std::size_t index = 0;
  for (; index + 3 <= bytes.size(); index += 3) {
    crc = kCrcSlice3[(crc >> 16U) ^ bytes[index]] ^
          kCrcSlice3[256U + (((crc >> 8U) & 0xFFU) ^ bytes[index + 1])] ^
          kCrcSlice3[512U + ((crc & 0xFFU) ^ bytes[index + 2])];
  }
  for (; index < bytes.size(); ++index) {
    const std::uint8_t byte = bytes[index];
    const std::uint32_t lookup =
        static_cast<std::uint32_t>(((crc >> 16U) ^ byte) & 0xFFU);
    crc = ((crc << 8U) & 0xFFFFFFU) ^ kCrcTable[lookup];
  }
  return crc;
}

Decoder::Decoder(Sink sink) : sink_(std::move(sink)) {}

void Decoder::feed(std::span<const std::uint8_t> bytes) {
  if (finished_) {
    if (bytes.empty()) {
      return;
    }
    finished_ = false;
  }
  feed(bytes.data(), bytes.size());
}

void Decoder::feed(const std::uint8_t* bytes, std::size_t size) {
  if (finished_) {
    if (size == 0) {
      return;
    }
    finished_ = false;
  }
  if (bytes == nullptr || size == 0) {
    return;
  }

  std::size_t consumed = 0;
  while (consumed < size) {
    if (size_ == buffer_.size()) {
      compact();
      if (size_ == buffer_.size()) {
        // A complete maximum-size frame must have been consumed by drain().
        drain(false);
        compact();
        if (size_ == buffer_.size()) {
          // Defensive: should be unreachable for valid state.
          emit_truncated(buffer_base_, static_cast<std::uint32_t>(size_), 0);
          size_ = 0;
          scan_ = 0;
        }
      }
    }
    const std::size_t free_space = buffer_.size() - size_;
    const std::size_t take = std::min(free_space, size - consumed);
    std::copy_n(bytes + consumed, take, buffer_.data() + size_);
    size_ += take;
    consumed += take;
    stats_.bytes_fed += take;
    drain(false);
    compact();
  }
}

void Decoder::finish() {
  if (finished_) {
    return;
  }
  if (stats_.bytes_fed == 0U) {
    if (!emitted_empty_stream_) {
      Event event;
      event.kind = EventKind::EmptyStream;
      event.field = "empty stream";
      emit(std::move(event));
      emitted_empty_stream_ = true;
    }
    finished_ = true;
    return;
  }

  drain(true);
  compact();
  finished_ = true;
}

void Decoder::reset() {
  stats_ = {};
  finished_ = false;
  emitted_empty_stream_ = false;
  state_ = State::Scanning;
  size_ = 0;
  scan_ = 0;
  buffer_base_ = 0;
}

void Decoder::drain(bool final) {
  while (scan_ < size_) {
    const std::uint8_t* begin = buffer_.data() + scan_;
    const std::uint8_t* end = buffer_.data() + size_;
    const std::uint8_t* preamble = std::find(begin, end, kPreamble);
    if (preamble == end) {
      scan_ = size_;
      state_ = State::Scanning;
      break;
    }
    const std::size_t frame_index =
        static_cast<std::size_t>(preamble - buffer_.data());
    scan_ = frame_index;
    const std::uint64_t frame_offset = buffer_base_ + frame_index;
    const std::size_t available = size_ - frame_index;

    if (available < 3U) {
      if (!final) {
        state_ = State::Incomplete;
        break;
      }
      emit_truncated(frame_offset, static_cast<std::uint32_t>(available), 0);
      ++scan_;
      state_ = State::Incomplete;
      continue;
    }

    const std::uint8_t second = buffer_[frame_index + 1U];
    const std::uint8_t third = buffer_[frame_index + 2U];
    const std::uint8_t reserved = static_cast<std::uint8_t>(second >> 2U);
    const std::uint16_t payload_length =
        static_cast<std::uint16_t>(((second & 0x03U) << 8U) | third);
    const std::size_t required = static_cast<std::size_t>(payload_length) + 6U;

    if (reserved != 0U) {
      emit_reserved(frame_offset, 8, payload_length, "frame reserved bits");
      ++scan_;
      state_ = State::Incomplete;
      continue;
    }
    if (available < required) {
      if (!final) {
        state_ = State::Incomplete;
        break;
      }
      emit_truncated(frame_offset, static_cast<std::uint32_t>(available),
                     static_cast<std::uint32_t>(required));
      ++scan_;
      state_ = State::Incomplete;
      continue;
    }

    const std::uint8_t* frame = buffer_.data() + frame_index;
    const std::uint32_t expected = crc24q(
        std::span<const std::uint8_t>(frame, static_cast<std::size_t>(
                                               payload_length) + 3U));
    const std::uint32_t actual =
        (static_cast<std::uint32_t>(frame[payload_length + 3U]) << 16U) |
        (static_cast<std::uint32_t>(frame[payload_length + 4U]) << 8U) |
        static_cast<std::uint32_t>(frame[payload_length + 5U]);

    if (expected != actual) {
      emit_crc_mismatch(frame_offset, payload_length, expected, actual);
      ++scan_;
      state_ = State::Incomplete;
      continue;
    }

    stats_.frames_crc_valid += 1U;
    if (payload_length == 0U) {
      stats_.zero_length_frames += 1U;
      Event event;
      event.kind = EventKind::ZeroLengthFrame;
      event.offset = frame_offset;
      event.bit_offset = frame_offset * 8U;
      event.frame_offset = frame_offset;
      event.payload_length = 0;
      event.frame_crc = actual;
      event.field = "zero-length payload";
      emit(std::move(event));
    } else {
      (void)decode_payload(frame_offset, payload_length, frame + 3U, actual);
    }
    scan_ = frame_index + required;
    state_ = State::Scanning;
  }
}

void Decoder::compact() {
  if (scan_ == 0U) {
    return;
  }
  const std::size_t remaining = size_ - scan_;
  if (remaining != 0U) {
    std::memmove(buffer_.data(), buffer_.data() + scan_, remaining);
  }
  buffer_base_ += scan_;
  size_ = remaining;
  scan_ = 0;
}

void Decoder::emit(const Event& event) {
  if (sink_) {
    sink_(event);
  }
}

void Decoder::emit_reserved(std::uint64_t frame_offset,
                            std::uint32_t payload_bit,
                            std::uint32_t frame_payload_length,
                            const char* field) {
  stats_.reserved_errors += 1U;
  Event event;
  event.kind = EventKind::ReservedBitsNonZero;
  event.offset = frame_offset + 1U;
  event.bit_offset = frame_offset * 8U + 8U;
  event.frame_offset = frame_offset;
  event.payload_length = static_cast<std::uint16_t>(frame_payload_length);
  event.field_relative_bit = payload_bit;
  event.field = field;
  emit(std::move(event));
}

void Decoder::emit_reserved_payload(std::uint64_t frame_offset,
                                    std::uint32_t payload_bit,
                                    std::uint32_t frame_payload_length,
                                    std::string_view field) {
  stats_.reserved_errors += 1U;
  Event event;
  event.kind = EventKind::ReservedBitsNonZero;
  event.offset = frame_offset + 3U + payload_bit / 8U;
  event.bit_offset = frame_offset * 8U + 24U + payload_bit;
  event.frame_offset = frame_offset;
  event.payload_length = static_cast<std::uint16_t>(frame_payload_length);
  event.field_relative_bit = payload_bit;
  event.field = field;
  emit(event);
}

void Decoder::emit_crc_mismatch(std::uint64_t frame_offset,
                                std::uint32_t payload_length,
                                std::uint32_t expected,
                                std::uint32_t actual) {
  stats_.crc_errors += 1U;
  Event event;
  event.kind = EventKind::CrcMismatch;
  event.offset = frame_offset + 3U + payload_length;
  event.bit_offset = event.offset * 8U;
  event.frame_offset = frame_offset;
  event.payload_length = static_cast<std::uint16_t>(payload_length);
  event.frame_crc = actual;
  event.expected_crc = expected;
  event.actual_crc = actual;
  event.field = "CRC-24Q";
  emit(std::move(event));
}

void Decoder::emit_field_error(std::uint64_t frame_offset,
                               std::uint32_t payload_length,
                               std::uint32_t field_payload_bit,
                               std::uint32_t required,
                               std::uint32_t available,
                               const char* field) {
  stats_.field_errors += 1U;
  Event event;
  event.kind = EventKind::FieldOutOfBounds;
  event.offset = frame_offset + 3U + field_payload_bit / 8U;
  event.bit_offset = frame_offset * 8U + 24U + field_payload_bit;
  event.frame_offset = frame_offset;
  event.payload_length = static_cast<std::uint16_t>(payload_length);
  event.field_relative_bit = field_payload_bit;
  event.required_bits = required;
  event.available_bits = available;
  event.field = field;
  emit(std::move(event));
}

void Decoder::emit_truncated(std::uint64_t frame_offset,
                             std::uint32_t bytes_received,
                             std::uint32_t required_bytes) {
  stats_.truncated_frames += 1U;
  Event event;
  event.kind = EventKind::TruncatedFrame;
  event.offset = frame_offset;
  event.bit_offset = frame_offset * 8U;
  event.frame_offset = frame_offset;
  event.bytes_received = bytes_received;
  event.required_bytes = required_bytes;
  event.field = "truncated frame";
  emit(std::move(event));
}

bool Decoder::decode_payload(std::uint64_t frame_offset,
                             std::uint16_t payload_length,
                             const std::uint8_t* payload,
                             std::uint32_t crc) {
  const std::uint32_t bits = static_cast<std::uint32_t>(payload_length) * 8U;
  if (bits < 12U) {
    emit_field_error(frame_offset, payload_length, 0, 12, bits,
                     "DF002 message number");
    return false;
  }
  const std::uint16_t message_number =
      static_cast<std::uint16_t>(read_bits_unchecked(payload, 0, 12));

  if (message_number == 1005U || message_number == 1006U) {
    StationCoordinates station;
    const char* failed_field = nullptr;
    std::uint32_t failed_bit = 0;
    const bool ok =
        message_number == 1005U
            ? fill_station<149>(payload, bits, message_number, station,
                                failed_field, failed_bit)
            : fill_station<165>(payload, bits, message_number, station,
                                failed_field, failed_bit);
    if (!ok) {
      const std::uint32_t available =
          failed_bit < bits ? bits - failed_bit : 0U;
      emit_field_error(frame_offset, payload_length, failed_bit,
                       required_for_field(failed_field), available,
                       failed_field);
      return false;
    }
    Event event;
    event.kind = EventKind::Message;
    event.message_kind = MessageKind::StationCoordinates;
    event.message_number = message_number;
    event.offset = frame_offset;
    event.bit_offset = frame_offset * 8U;
    event.frame_offset = frame_offset;
    event.payload_length = payload_length;
    event.frame_crc = crc;
    event.data = station;
    stats_.messages += 1U;
    emit(std::move(event));
    return true;
  }

  if (message_number == 1004U || message_number == 1012U) {
    LegacyObservations observations;
    const char* failed_field = nullptr;
    std::uint32_t failed_bit = 0;
    const bool ok = message_number == 1004U
                        ? decode_1004(payload, bits, observations,
                                      failed_field, failed_bit)
                        : decode_1012(payload, bits, observations,
                                      failed_field, failed_bit);
    if (!ok) {
      const std::uint32_t available =
          failed_bit < bits ? bits - failed_bit : 0U;
      std::uint32_t required = 1;
      if (failed_field != nullptr) {
        required = required_for_field(failed_field);
      }
      emit_field_error(frame_offset, payload_length, failed_bit, required,
                       available, failed_field);
      return false;
    }
    Event event;
    event.kind = EventKind::Message;
    event.message_kind = MessageKind::LegacyObservations;
    event.message_number = message_number;
    event.offset = frame_offset;
    event.bit_offset = frame_offset * 8U;
    event.frame_offset = frame_offset;
    event.payload_length = payload_length;
    event.frame_crc = crc;
    event.data = observations;
    stats_.messages += 1U;
    emit(std::move(event));
    return true;
  }

  if (is_msm4_or_7(message_number)) {
    MsmObservations msm;
    const char* failed_field = nullptr;
    std::uint32_t failed_bit = 0;
    std::uint32_t failed_required = 0;
    bool reserved_error = false;
    const bool ok = decode_msm(payload, bits, message_number, msm,
                               failed_field, failed_bit, failed_required,
                               reserved_error);
    if (!ok) {
      if (reserved_error) {
        emit_reserved_payload(frame_offset, failed_bit, payload_length,
                              failed_field);
        return false;
      }
      const std::uint32_t available =
          failed_bit < bits ? bits - failed_bit : 0U;
      emit_field_error(frame_offset, payload_length, failed_bit,
                       failed_required != 0U ? failed_required : 1U,
                       available, failed_field);
      return false;
    }
    Event event;
    event.kind = EventKind::Message;
    event.message_kind = MessageKind::MsmObservations;
    event.message_number = message_number;
    event.offset = frame_offset;
    event.bit_offset = frame_offset * 8U;
    event.frame_offset = frame_offset;
    event.payload_length = payload_length;
    event.frame_crc = crc;
    event.data = msm;
    stats_.messages += 1U;
    emit(std::move(event));
    return true;
  }

  UnknownSummary summary;
  summary.message_number = message_number;
  summary.payload_length = payload_length;
  summary.crc = crc;
  const std::size_t prefix =
      std::min<std::size_t>(payload_length, summary.payload_prefix.size());
  summary.prefix_length = static_cast<std::uint8_t>(prefix);
  std::copy_n(payload, prefix, summary.payload_prefix.begin());

  Event event;
  event.kind = EventKind::Message;
  event.message_kind = MessageKind::Unknown;
  event.message_number = message_number;
  event.offset = frame_offset;
  event.bit_offset = frame_offset * 8U;
  event.frame_offset = frame_offset;
  event.payload_length = payload_length;
  event.frame_crc = crc;
  event.data = summary;
  stats_.messages += 1U;
  stats_.unknown_messages += 1U;
  emit(std::move(event));
  return true;
}

std::string_view to_string(EventKind kind) noexcept {
  switch (kind) {
    case EventKind::EmptyStream:
      return "empty_stream";
    case EventKind::Message:
      return "message";
    case EventKind::ZeroLengthFrame:
      return "zero_length_frame";
    case EventKind::TruncatedFrame:
      return "truncated_frame";
    case EventKind::ReservedBitsNonZero:
      return "reserved_bits_nonzero";
    case EventKind::CrcMismatch:
      return "crc_mismatch";
    case EventKind::FieldOutOfBounds:
      return "field_out_of_bounds";
  }
  return "unknown";
}

std::string_view to_string(MessageKind kind) noexcept {
  switch (kind) {
    case MessageKind::Unknown:
      return "unknown";
    case MessageKind::StationCoordinates:
      return "station_coordinates";
    case MessageKind::LegacyObservations:
      return "legacy_observations";
    case MessageKind::MsmObservations:
      return "msm_observations";
  }
  return "unknown";
}

std::string_view to_string(Constellation constellation) noexcept {
  switch (constellation) {
    case Constellation::Unknown:
      return "unknown";
    case Constellation::Gps:
      return "GPS";
    case Constellation::Glonass:
      return "GLONASS";
    case Constellation::Galileo:
      return "Galileo";
    case Constellation::Sbas:
      return "SBAS";
    case Constellation::Qzss:
      return "QZSS";
    case Constellation::BeiDou:
      return "BeiDou";
    case Constellation::NavIc:
      return "NavIC";
  }
  return "unknown";
}

}  // namespace rtcm
