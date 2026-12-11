#include "rtcm/decoder.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <random>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(condition)                                                     \
  do {                                                                       \
    if (!(condition)) {                                                      \
      std::cerr << __FILE__ << ':' << __LINE__                               \
                << ": check failed: " #condition << '\n';                    \
      ++g_failures;                                                          \
    }                                                                        \
  } while (false)

struct BitWriter {
  std::vector<std::uint8_t> bytes;
  std::uint32_t bit = 0;

  void put(std::uint64_t value, unsigned count) {
    for (unsigned i = 0; i < count; ++i) {
      const unsigned target = bit >> 3U;
      if (target >= bytes.size()) {
        bytes.push_back(0);
      }
      const unsigned shift = count - i - 1U;
      if (((value >> shift) & 1U) != 0U) {
        bytes[target] |= static_cast<std::uint8_t>(0x80U >> (bit & 7U));
      }
      ++bit;
    }
  }

  void put_signed(std::int64_t value, unsigned count) {
    const std::uint64_t mask =
        count == 64 ? ~std::uint64_t{0} : ((std::uint64_t{1} << count) - 1U);
    put(static_cast<std::uint64_t>(value) & mask, count);
  }
};

std::vector<std::uint8_t> make_frame(const std::vector<std::uint8_t>& payload,
                                     unsigned reserved = 0) {
  std::vector<std::uint8_t> frame;
  frame.reserve(payload.size() + 6U);
  frame.push_back(rtcm::kPreamble);
  frame.push_back(static_cast<std::uint8_t>(
      (reserved << 2U) | ((payload.size() >> 8U) & 0x03U)));
  frame.push_back(static_cast<std::uint8_t>(payload.size() & 0xFFU));
  frame.insert(frame.end(), payload.begin(), payload.end());
  const std::uint32_t crc =
      rtcm::crc24q(std::span<const std::uint8_t>(frame));
  frame.push_back(static_cast<std::uint8_t>(crc >> 16U));
  frame.push_back(static_cast<std::uint8_t>(crc >> 8U));
  frame.push_back(static_cast<std::uint8_t>(crc));
  return frame;
}

std::vector<std::uint8_t> make_1005(std::uint16_t station_id,
                                    std::int64_t x, std::int64_t y,
                                    std::int64_t z) {
  BitWriter writer;
  writer.put(1005, 12);
  writer.put(station_id, 12);
  writer.put(2024, 6);
  writer.put(1, 1);
  writer.put(0, 1);
  writer.put(1, 1);
  writer.put(0, 1);
  writer.put_signed(x, 38);
  writer.put(0, 1);
  writer.put_signed(y, 38);
  writer.put_signed(z, 38);
  return make_frame(writer.bytes);
}

std::vector<std::uint8_t> make_1006(std::uint16_t station_id, std::int64_t x,
                                    std::int64_t y, std::int64_t z,
                                    std::uint16_t height) {
  BitWriter writer;
  writer.put(1006, 12);
  writer.put(station_id, 12);
  writer.put(14, 6);
  writer.put(1, 1);
  writer.put(1, 1);
  writer.put(1, 1);
  writer.put(1, 1);
  writer.put_signed(x, 38);
  writer.put(1, 1);
  writer.put_signed(y, 38);
  writer.put_signed(z, 38);
  writer.put(height, 16);
  return make_frame(writer.bytes);
}

std::vector<std::uint8_t> make_1004() {
  BitWriter writer;
  writer.put(1004, 12);
  writer.put(77, 12);
  writer.put(123456789, 30);
  writer.put(1, 1);
  writer.put(2, 5);
  writer.put(0, 1);
  writer.put(5, 3);

  writer.put(7, 6);
  writer.put(1, 1);
  writer.put(1000, 24);
  writer.put_signed(-100, 20);
  writer.put(10, 7);
  writer.put(11, 8);
  writer.put(42, 8);
  writer.put(2, 2);
  writer.put(5, 14);
  writer.put_signed(200, 20);
  writer.put(12, 7);
  writer.put(13, 8);
  writer.put(35, 8);

  writer.put(19, 6);
  writer.put(0, 1);
  writer.put(2000, 24);
  writer.put_signed(300, 20);
  writer.put(20, 7);
  writer.put(21, 8);
  writer.put(44, 8);
  writer.put(1, 2);
  writer.put(9, 14);
  writer.put_signed(-400, 20);
  writer.put(22, 7);
  writer.put(23, 8);
  writer.put(38, 8);
  return make_frame(writer.bytes);
}

std::vector<std::uint8_t> make_1012() {
  BitWriter writer;
  writer.put(1012, 12);
  writer.put(88, 12);
  writer.put(1234567, 27);
  writer.put(1, 1);
  writer.put(1, 5);
  writer.put(0, 1);
  writer.put(6, 3);

  writer.put(5, 6);
  writer.put(1, 1);
  writer.put(7, 5);
  writer.put(3000, 25);
  writer.put_signed(-250, 20);
  writer.put(31, 7);
  writer.put(32, 7);
  writer.put(51, 8);
  writer.put(2, 2);
  writer.put(17, 14);
  writer.put_signed(400, 20);
  writer.put(33, 7);
  writer.put(34, 7);
  writer.put(47, 8);
  return make_frame(writer.bytes);
}

struct MsmSpec {
  std::uint16_t message_number = 1074;
  std::array<std::uint8_t, 3> satellite_ids{3, 6, 12};
  std::array<std::uint8_t, 2> signal_ids{1, 3};
  std::vector<bool> cells{true, false, true, true, true, false};
};

std::vector<std::uint8_t> make_msm4(const MsmSpec& spec,
                                    unsigned msm_reserved = 0) {
  const std::size_t nsat = spec.satellite_ids.size();
  const std::size_t nsig = spec.signal_ids.size();
  BitWriter writer;
  writer.put(spec.message_number, 12);
  writer.put(401, 12);
  writer.put(777, 30);
  writer.put(0, 1);
  writer.put(2, 3);
  writer.put(msm_reserved, 7);
  writer.put(1, 2);
  writer.put(2, 2);
  writer.put(0, 1);
  writer.put(3, 3);

  std::uint64_t sat_mask = 0;
  for (const std::uint8_t id : spec.satellite_ids) {
    sat_mask |= std::uint64_t{1} << (64U - id);
  }
  std::uint32_t sig_mask = 0;
  for (const std::uint8_t id : spec.signal_ids) {
    sig_mask |= std::uint32_t{1} << (32U - id);
  }
  writer.put(sat_mask, 64);
  writer.put(sig_mask, 32);
  for (std::size_t i = 0; i < nsat * nsig; ++i) {
    writer.put(spec.cells.at(i) ? 1U : 0U, 1);
  }

  const std::array<std::uint8_t, 3> rough{12, 255, 30};
  const std::array<std::uint16_t, 3> frac{512, 0, 768};
  for (std::size_t i = 0; i < nsat; ++i) {
    writer.put(rough[i], 8);
  }
  for (std::size_t i = 0; i < nsat; ++i) {
    writer.put(frac[i], 10);
  }

  const std::array<std::int32_t, 4> pr{100, -200, 0, 500};
  const std::array<std::int32_t, 4> phase{2000, -3000, 1000, 2500};
  const std::array<std::uint16_t, 4> lock{10, 11, 12, 13};
  const std::array<std::uint16_t, 4> cnr{20, 21, 22, 23};
  const std::array<bool, 4> half{false, true, false, true};
  for (const auto value : pr) {
    writer.put_signed(value, 15);
  }
  for (const auto value : phase) {
    writer.put_signed(value, 22);
  }
  for (const auto value : lock) {
    writer.put(value, 4);
  }
  for (const auto value : half) {
    writer.put(value ? 1U : 0U, 1);
  }
  for (const auto value : cnr) {
    writer.put(value, 6);
  }
  return make_frame(writer.bytes);
}

std::vector<std::uint8_t> make_msm7() {
  MsmSpec spec;
  spec.message_number = 1077;
  BitWriter writer;
  writer.put(1077, 12);
  writer.put(402, 12);
  writer.put(888, 30);
  writer.put(1, 1);
  writer.put(3, 3);
  writer.put(0, 7);
  writer.put(0, 2);
  writer.put(1, 2);
  writer.put(1, 1);
  writer.put(4, 3);

  std::uint64_t sat_mask = 0;
  for (const std::uint8_t id : spec.satellite_ids) {
    sat_mask |= std::uint64_t{1} << (64U - id);
  }
  std::uint32_t sig_mask = 0;
  for (const std::uint8_t id : spec.signal_ids) {
    sig_mask |= std::uint32_t{1} << (32U - id);
  }
  writer.put(sat_mask, 64);
  writer.put(sig_mask, 32);
  for (const bool selected : spec.cells) {
    writer.put(selected ? 1U : 0U, 1);
  }

  const std::array<std::uint8_t, 3> rough{20, 40, 60};
  const std::array<std::uint8_t, 3> ext{1, 2, 3};
  const std::array<std::uint16_t, 3> frac{0, 256, 768};
  const std::array<std::int16_t, 3> rough_rate{-100, 50, -400};
  for (const auto value : rough) {
    writer.put(value, 8);
  }
  for (const auto value : ext) {
    writer.put(value, 4);
  }
  for (const auto value : frac) {
    writer.put(value, 10);
  }
  for (const auto value : rough_rate) {
    writer.put_signed(value, 14);
  }

  const std::array<std::int32_t, 4> pr{10000, -20000, 0, 5000};
  const std::array<std::int32_t, 4> phase{200000, -300000, 100000, 250000};
  const std::array<std::uint16_t, 4> lock{100, 150, 200, 250};
  const std::array<std::uint16_t, 4> cnr{800, 810, 820, 830};
  const std::array<bool, 4> half{false, false, true, false};
  const std::array<std::int16_t, 4> rate{10, -20, 30, -40};
  for (const auto value : pr) {
    writer.put_signed(value, 20);
  }
  for (const auto value : phase) {
    writer.put_signed(value, 24);
  }
  for (const auto value : lock) {
    writer.put(value, 10);
  }
  for (const auto value : half) {
    writer.put(value ? 1U : 0U, 1);
  }
  for (const auto value : cnr) {
    writer.put(value, 10);
  }
  for (const auto value : rate) {
    writer.put_signed(value, 15);
  }
  return make_frame(writer.bytes);
}

std::vector<rtcm::Event> run_decoder(
    const std::vector<std::uint8_t>& bytes, bool whole,
    const std::vector<std::size_t>* chunks = nullptr) {
  std::vector<rtcm::Event> events;
  rtcm::Decoder decoder([&events](const rtcm::Event& event) {
    events.push_back(event);
  });
  if (whole) {
    decoder.feed(bytes);
  } else {
    std::size_t offset = 0;
    std::size_t chunk_index = 0;
    while (offset < bytes.size()) {
      std::size_t size = 1;
      if (chunks != nullptr && !chunks->empty()) {
        size = (*chunks)[chunk_index % chunks->size()];
        ++chunk_index;
      }
      size = std::min(size, bytes.size() - offset);
      decoder.feed(std::span<const std::uint8_t>(bytes.data() + offset, size));
      offset += size;
    }
  }
  decoder.finish();
  return events;
}

const rtcm::Event* first_of_kind(const std::vector<rtcm::Event>& events,
                                 rtcm::EventKind kind) {
  const auto it = std::find_if(events.begin(), events.end(),
                               [kind](const rtcm::Event& event) {
                                 return event.kind == kind;
                               });
  return it == events.end() ? nullptr : &*it;
}

void append(std::vector<std::uint8_t>& target,
            const std::vector<std::uint8_t>& source) {
  target.insert(target.end(), source.begin(), source.end());
}

void test_empty_zero_truncated() {
  {
    const std::vector<rtcm::Event> events = run_decoder({}, true);
    CHECK(events.size() == 1);
    CHECK(events[0].kind == rtcm::EventKind::EmptyStream);
    CHECK(events[0].offset == 0);
  }
  {
    const std::vector<std::uint8_t> zero = make_frame({});
    const std::vector<rtcm::Event> events = run_decoder(zero, true);
    CHECK(events.size() == 1);
    CHECK(events[0].kind == rtcm::EventKind::ZeroLengthFrame);
    CHECK(events[0].frame_offset == 0);
    CHECK(events[0].payload_length == 0);
  }
  {
    const std::vector<std::uint8_t> truncated{rtcm::kPreamble, 0x00, 0x13};
    const std::vector<rtcm::Event> events = run_decoder(truncated, true);
    CHECK(events.size() == 1);
    CHECK(events[0].kind == rtcm::EventKind::TruncatedFrame);
    CHECK(events[0].frame_offset == 0);
    CHECK(events[0].bytes_received == 3);
    CHECK(events[0].required_bytes == 25);
  }
}

void test_station_and_fixture() {
  const std::vector<std::uint8_t> fixture{
      0xD3, 0x00, 0x13, 0x3E, 0xD7, 0xD3, 0x02, 0x02, 0x98, 0x0E, 0xDE,
      0xEF, 0x34, 0xB4, 0xBD, 0x62, 0xAC, 0x09, 0x41, 0x98, 0x6F, 0x33,
      0x36, 0x0B, 0x98};
  const std::vector<rtcm::Event> events = run_decoder(fixture, true);
  CHECK(events.size() == 1);
  CHECK(events[0].kind == rtcm::EventKind::Message);
  CHECK(events[0].message_number == 1005);
  CHECK(events[0].frame_crc == 0x360B98);
  const auto* station =
      std::get_if<rtcm::StationCoordinates>(&events[0].data);
  CHECK(station != nullptr);
  if (station != nullptr) {
    CHECK(station->station_id == 2003);
    CHECK(station->ecef_x_raw == 11141045999LL);
    CHECK(station->ecef_y_raw == 113185304918LL);
    CHECK(station->ecef_z_raw == 4969401830LL);
    CHECK(station->has_antenna_height == false);
  }

  const std::vector<std::uint8_t> frame =
      make_1006(17, -2130000, 42000000, 1250000, 15000);
  const std::vector<rtcm::Event> events2 = run_decoder(frame, true);
  CHECK(events2.size() == 1);
  const auto* station2 = std::get_if<rtcm::StationCoordinates>(&events2[0].data);
  CHECK(station2 != nullptr);
  if (station2 != nullptr) {
    CHECK(station2->station_id == 17);
    CHECK(station2->itrf_realization_year == 14);
    CHECK(station2->gps_indicator);
    CHECK(station2->glonass_indicator);
    CHECK(station2->galileo_indicator);
    CHECK(station2->reference_station_indicator);
    CHECK(station2->single_receiver_oscillator);
    CHECK(station2->ecef_x_raw == -2130000);
    CHECK(station2->ecef_y_raw == 42000000);
    CHECK(station2->ecef_z_raw == 1250000);
    CHECK(std::abs(station2->ecef_x_m - (-213.0)) < 1e-9);
    CHECK(station2->has_antenna_height);
    CHECK(station2->antenna_height_raw == 15000);
    CHECK(std::abs(station2->antenna_height_m - 1.5) < 1e-9);
  }
}

void test_legacy() {
  {
    const std::vector<std::uint8_t> frame = make_1004();
    const std::vector<rtcm::Event> events = run_decoder(frame, true);
    CHECK(events.size() == 1);
    const auto* legacy =
        std::get_if<rtcm::LegacyObservations>(&events[0].data);
    CHECK(legacy != nullptr);
    if (legacy != nullptr) {
      CHECK(legacy->message_number == 1004);
      CHECK(legacy->station_id == 77);
      CHECK(legacy->epoch_raw == 123456789);
      CHECK(legacy->synchronous_gnss);
      CHECK(legacy->satellite_count == 2);
      CHECK(legacy->smoothing_interval == 5);
      CHECK(legacy->satellites[0].satellite_id == 7);
      CHECK(legacy->satellites[0].l1_pseudorange_raw == 1000);
      CHECK(legacy->satellites[0].l1_phase_range_delta_raw == -100);
      CHECK(legacy->satellites[0].l1_cnr_raw == 42);
      CHECK(legacy->satellites[0].l2_pseudorange_delta_raw == 5);
      CHECK(legacy->satellites[0].l2_phase_range_delta_raw == 200);
      CHECK(std::abs(legacy->satellites[0].l1_pseudorange_m - 20.0) < 1e-9);
      CHECK(std::abs(legacy->satellites[0].l1_phase_range_delta_m +
                     0.01) < 1e-9);
      CHECK(legacy->satellites[1].satellite_id == 19);
    }
  }
  {
    const std::vector<std::uint8_t> frame = make_1012();
    const std::vector<rtcm::Event> events = run_decoder(frame, true);
    CHECK(events.size() == 1);
    const auto* legacy =
        std::get_if<rtcm::LegacyObservations>(&events[0].data);
    CHECK(legacy != nullptr);
    if (legacy != nullptr) {
      CHECK(legacy->message_number == 1012);
      CHECK(legacy->glonass);
      CHECK(legacy->station_id == 88);
      CHECK(legacy->epoch_raw == 1234567);
      CHECK(legacy->satellite_count == 1);
      CHECK(legacy->satellites[0].satellite_id == 5);
      CHECK(legacy->satellites[0].frequency_channel == 7);
      CHECK(legacy->satellites[0].l1_pseudorange_raw == 3000);
      CHECK(legacy->satellites[0].l1_phase_range_delta_raw == -250);
      CHECK(legacy->satellites[0].l2_pseudorange_delta_raw == 17);
    }
  }
}

void test_msm4() {
  const MsmSpec spec;
  const std::vector<std::uint8_t> frame = make_msm4(spec);
  const std::vector<rtcm::Event> events = run_decoder(frame, true);
  CHECK(events.size() == 1);
  const auto* msm = std::get_if<rtcm::MsmObservations>(&events[0].data);
  CHECK(msm != nullptr);
  if (msm == nullptr) {
    return;
  }
  CHECK(msm->message_number == 1074);
  CHECK(msm->constellation == rtcm::Constellation::Gps);
  CHECK(msm->msm_type == 4);
  CHECK(msm->station_id == 401);
  CHECK(msm->epoch_raw == 777);
  CHECK(msm->satellite_count == 3);
  CHECK(msm->signal_count == 2);
  CHECK(msm->cell_count == 4);
  CHECK(msm->cell_mask_width == 6);
  CHECK(msm->cell_mask == 0b101110U);
  CHECK(msm->satellites[0].satellite_id == 3);
  CHECK(msm->satellites[1].satellite_id == 6);
  CHECK(msm->satellites[2].satellite_id == 12);
  CHECK(msm->satellites[0].rough_range_integer_raw == 12);
  CHECK(msm->satellites[0].rough_range_modulo_raw == 512);
  CHECK(msm->satellites[1].rough_range_integer_raw == 255);
  CHECK(msm->cells[0].satellite_id == 3);
  CHECK(msm->cells[0].signal_id == 1);
  CHECK(msm->cells[1].satellite_id == 6);
  CHECK(msm->cells[1].signal_id == 1);
  CHECK(msm->cells[2].satellite_id == 6);
  CHECK(msm->cells[2].signal_id == 3);
  CHECK(msm->cells[3].satellite_id == 12);
  CHECK(msm->cells[3].signal_id == 1);
  CHECK(msm->cells[0].fine_pseudorange_raw == 100);
  CHECK(msm->cells[0].fine_phase_range_raw == 2000);
  CHECK(msm->cells[0].lock_time_indicator_raw == 10);
  CHECK(msm->cells[0].cnr_raw == 20);
  CHECK(msm->cells[0].pseudorange_valid);
  const double expected_pr =
      (12.0 + 512.0 / 1024.0 + 100.0 * std::ldexp(1.0, -24)) *
      299792.458;
  CHECK(std::abs(msm->cells[0].pseudorange_m - expected_pr) < 1e-7);
  CHECK(!msm->cells[2].pseudorange_valid);
  CHECK(msm->cells[2].phase_valid == false);
}

void test_msm7() {
  const std::vector<std::uint8_t> frame = make_msm7();
  const std::vector<rtcm::Event> events = run_decoder(frame, true);
  CHECK(events.size() == 1);
  const auto* msm = std::get_if<rtcm::MsmObservations>(&events[0].data);
  CHECK(msm != nullptr);
  if (msm == nullptr) {
    return;
  }
  CHECK(msm->message_number == 1077);
  CHECK(msm->msm_type == 7);
  CHECK(msm->multiple_message);
  CHECK(msm->iods == 3);
  CHECK(msm->clock_steering == 0);
  CHECK(msm->external_clock == 1);
  CHECK(msm->divergence_free_smoothing);
  CHECK(msm->smoothing_interval == 4);
  CHECK(msm->satellite_count == 3);
  CHECK(msm->signal_count == 2);
  CHECK(msm->cell_count == 4);
  CHECK(msm->cell_mask_width == 6);
  CHECK(msm->cell_mask == 0b101110U);
  CHECK(msm->satellites[1].extended_info_raw == 2);
  CHECK(msm->satellites[2].rough_phase_rate_raw == -400);
  CHECK(msm->cells[0].fine_pseudorange_raw == 10000);
  CHECK(msm->cells[0].fine_phase_range_raw == 200000);
  CHECK(msm->cells[0].lock_time_indicator_raw == 100);
  CHECK(msm->cells[0].cnr_raw == 800);
  CHECK(msm->cells[0].fine_phase_rate_raw == 10);
  CHECK(std::abs(msm->cells[0].cnr_db_hz - 50.0) < 1e-9);
  const double expected_pr =
      (20.0 + 0.0 + 10000.0 * std::ldexp(1.0, -29)) * 299792.458;
  CHECK(std::abs(msm->cells[0].pseudorange_m - expected_pr) < 1e-7);
}

void test_unknown_and_errors() {
  {
    BitWriter writer;
    writer.put(1099, 12);
    writer.put(0xABCD, 16);
    const std::vector<rtcm::Event> events =
        run_decoder(make_frame(writer.bytes), true);
    CHECK(events.size() == 1);
    const auto* summary = std::get_if<rtcm::UnknownSummary>(&events[0].data);
    CHECK(summary != nullptr);
    if (summary != nullptr) {
      CHECK(summary->message_number == 1099);
      CHECK(summary->payload_length == 4);
      CHECK(summary->prefix_length == 4);
    }
  }
  {
    const std::vector<std::uint8_t> good = make_1005(17, 1, 2, 3);
    const std::vector<std::uint8_t> bad =
        make_frame({0x3E, 0xD7}, 0x10);
    std::vector<std::uint8_t> stream = bad;
    append(stream, good);
    const std::vector<rtcm::Event> events = run_decoder(stream, true);
    CHECK(events.size() == 2);
    CHECK(events[0].kind == rtcm::EventKind::ReservedBitsNonZero);
    CHECK(events[0].frame_offset == 0);
    CHECK(events[0].offset == 1);
    CHECK(events[0].bit_offset == 8);
    CHECK(events[1].kind == rtcm::EventKind::Message);
    CHECK(events[1].frame_offset == bad.size());
  }
  {
    std::vector<std::uint8_t> bad = make_1005(17, 1, 2, 3);
    bad.back() ^= 0xFF;
    const std::vector<std::uint8_t> good = make_1005(18, 4, 5, 6);
    std::vector<std::uint8_t> stream = bad;
    append(stream, good);
    const std::vector<rtcm::Event> events = run_decoder(stream, true);
    CHECK(events.size() == 2);
    CHECK(events[0].kind == rtcm::EventKind::CrcMismatch);
    CHECK(events[0].frame_offset == 0);
    CHECK(events[0].offset == 22);
    CHECK(events[1].kind == rtcm::EventKind::Message);
    CHECK(events[1].frame_offset == bad.size());
  }
  {
    BitWriter writer;
    writer.put(1006, 12);
    const std::vector<rtcm::Event> events =
        run_decoder(make_frame(writer.bytes), true);
    CHECK(events.size() == 1);
    CHECK(events[0].kind == rtcm::EventKind::FieldOutOfBounds);
    CHECK(events[0].field_relative_bit == 12);
    CHECK(events[0].required_bits == 12);
    CHECK(events[0].available_bits == 4);
  }
  {
    BitWriter writer;
    writer.put(1074, 12);
    writer.put(0, 12);
    writer.put(0, 30);
    writer.put(0, 1);
    writer.put(0, 3);
    writer.put(0, 7);
    writer.put(0, 2);
    writer.put(0, 2);
    writer.put(0, 1);
    writer.put(0, 3);
    std::uint64_t sat_mask = 0;
    for (unsigned id = 1; id <= 8; ++id) {
      sat_mask |= std::uint64_t{1} << (64U - id);
    }
    std::uint32_t sig_mask = 0;
    for (unsigned id = 1; id <= 9; ++id) {
      sig_mask |= std::uint32_t{1} << (32U - id);
    }
    writer.put(sat_mask, 64);
    writer.put(sig_mask, 32);
    writer.put(0, 1);
    const std::vector<rtcm::Event> events =
        run_decoder(make_frame(writer.bytes), true);
    CHECK(events.size() == 1);
    CHECK(events[0].kind == rtcm::EventKind::FieldOutOfBounds);
    CHECK(events[0].field_relative_bit == 169);
    CHECK(events[0].required_bits == 72);
  }
  {
    const MsmSpec spec;
    const std::vector<std::uint8_t> bad = make_msm4(spec, 1);
    const std::vector<std::uint8_t> good = make_1005(19, 7, 8, 9);
    std::vector<std::uint8_t> stream = bad;
    append(stream, good);
    const std::vector<rtcm::Event> events = run_decoder(stream, true);
    CHECK(events.size() == 2);
    CHECK(events[0].kind == rtcm::EventKind::ReservedBitsNonZero);
    CHECK(events[0].field_relative_bit == 58);
    CHECK(events[0].offset == 10);
    CHECK(events[0].bit_offset == 82);
    CHECK(events[1].kind == rtcm::EventKind::Message);
    CHECK(events[1].frame_offset == bad.size());
  }
}

void test_final_recovery_inside_truncated_candidate() {
  const std::vector<std::uint8_t> good = make_1006(7, 8, 9, 10, 11);
  std::vector<std::uint8_t> stream{rtcm::kPreamble, 0x03, 0xFF};
  append(stream, good);
  const std::vector<rtcm::Event> events = run_decoder(stream, true);
  const rtcm::Event* truncated =
      first_of_kind(events, rtcm::EventKind::TruncatedFrame);
  const rtcm::Event* message =
      first_of_kind(events, rtcm::EventKind::Message);
  CHECK(truncated != nullptr);
  CHECK(message != nullptr);
  if (truncated != nullptr) {
    CHECK(truncated->frame_offset == 0);
  }
  if (message != nullptr) {
    CHECK(message->frame_offset == 3);
  }
}

void test_chunk_equivalence() {
  std::vector<std::uint8_t> stream;
  append(stream, make_1005(1, 10, 20, 30));
  append(stream, make_frame({0x3E, 0xD7}, 0x20));
  const std::vector<std::uint8_t> zero = make_frame({});
  append(stream, zero);
  append(stream, make_1006(2, -10, -20, -30, 5));
  append(stream, make_1004());
  append(stream, make_msm4(MsmSpec{}));
  append(stream, make_msm7());
  append(stream, make_1012());
  append(stream, make_frame({0x3E, 0xD7}));
  append(stream, std::vector<std::uint8_t>{rtcm::kPreamble, 0x00});

  const std::vector<rtcm::Event> whole = run_decoder(stream, true);
  const std::vector<std::size_t> chunks{1, 7, 2, 31, 3, 5, 1024};
  const std::vector<rtcm::Event> split = run_decoder(stream, false, &chunks);
  CHECK(whole.size() == split.size());
  CHECK(whole == split);

  const std::vector<std::size_t> one{1};
  const std::vector<rtcm::Event> one_by_one =
      run_decoder(stream, false, &one);
  CHECK(whole == one_by_one);
}

void test_randomized_chunk_equivalence() {
  std::mt19937 rng(0x5EED1234U);
  for (unsigned round = 0; round < 24; ++round) {
    std::vector<std::uint8_t> stream;
    const std::size_t size = 64U + rng() % 4096U;
    stream.reserve(size + 256U);
    for (std::size_t i = 0; i < size; ++i) {
      stream.push_back(static_cast<std::uint8_t>(rng() & 0xFFU));
    }
    if ((round & 1U) == 0U) {
      append(stream, make_1005(1, 100, 200, 300));
    }
    if ((round % 3U) == 0U) {
      append(stream, make_msm4(MsmSpec{}));
    }
    if ((round & 3U) == 0U) {
      append(stream, make_1006(2, -1, -2, -3, 4));
    }

    std::vector<std::size_t> chunks;
    for (unsigned i = 0; i < 12; ++i) {
      chunks.push_back(1U + rng() % 97U);
    }
    const std::vector<rtcm::Event> whole = run_decoder(stream, true);
    const std::vector<rtcm::Event> split =
        run_decoder(stream, false, &chunks);
    CHECK(whole == split);
  }
}

void test_noise_prefix_and_buffering() {
  std::vector<std::uint8_t> stream(1000, 0x55);
  append(stream, make_1005(3, 1, 1, 1));
  std::vector<std::uint8_t> huge(3U * 1024U * 1024U, 0x33);
  std::vector<rtcm::Event> events;
  rtcm::Decoder decoder([&events](const rtcm::Event& event) {
    events.push_back(event);
  });
  decoder.feed(stream);
  CHECK(decoder.buffered_bytes() <= rtcm::Decoder::max_buffered_bytes());
  for (std::size_t i = 0; i < huge.size(); i += 4096) {
    const std::size_t take = std::min<std::size_t>(4096, huge.size() - i);
    decoder.feed(std::span<const std::uint8_t>(huge.data() + i, take));
    CHECK(decoder.buffered_bytes() <= rtcm::Decoder::max_buffered_bytes());
  }
  decoder.finish();
  CHECK(events.size() == 1);
  CHECK(events[0].kind == rtcm::EventKind::Message);
  CHECK(events[0].frame_offset == 1000);
}

}  // namespace

int main() {
  test_empty_zero_truncated();
  test_station_and_fixture();
  test_legacy();
  test_msm4();
  test_msm7();
  test_unknown_and_errors();
  test_final_recovery_inside_truncated_candidate();
  test_chunk_equivalence();
  test_randomized_chunk_equivalence();
  test_noise_prefix_and_buffering();

  if (g_failures == 0) {
    std::cout << "all rtcm_stream tests passed\n";
    return EXIT_SUCCESS;
  }
  std::cerr << g_failures << " check(s) failed\n";
  return EXIT_FAILURE;
}
