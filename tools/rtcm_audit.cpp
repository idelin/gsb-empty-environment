#include "rtcm/decoder.hpp"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace {

void print_common(const rtcm::Event& event) {
  std::cout << "\"event\":\"" << rtcm::to_string(event.kind) << "\""
            << ",\"offset\":" << event.offset
            << ",\"bit_offset\":" << event.bit_offset
            << ",\"frame_offset\":" << event.frame_offset;
  if (event.payload_length != 0U) {
    std::cout << ",\"payload_length\":" << event.payload_length;
  }
  if (event.frame_crc != 0U) {
    std::cout << ",\"crc\":" << event.frame_crc;
  }
}

void print_station(const rtcm::StationCoordinates& station) {
  std::cout << ",\"message_kind\":\"station_coordinates\""
            << ",\"station_id\":" << station.station_id
            << ",\"itrf_year\":" << static_cast<unsigned>(
                   station.itrf_realization_year)
            << ",\"gps\":" << (station.gps_indicator ? "true" : "false")
            << ",\"glonass\":" << (station.glonass_indicator ? "true" : "false")
            << ",\"galileo\":" << (station.galileo_indicator ? "true" : "false")
            << ",\"reference_station\":"
            << (station.reference_station_indicator ? "true" : "false")
            << ",\"single_receiver_oscillator\":"
            << (station.single_receiver_oscillator ? "true" : "false")
            << ",\"ecef_x_raw\":" << station.ecef_x_raw
            << ",\"ecef_y_raw\":" << station.ecef_y_raw
            << ",\"ecef_z_raw\":" << station.ecef_z_raw
            << std::setprecision(12) << ",\"ecef_x_m\":" << station.ecef_x_m
            << ",\"ecef_y_m\":" << station.ecef_y_m
            << ",\"ecef_z_m\":" << station.ecef_z_m
            << ",\"antenna_height_raw\":" << station.antenna_height_raw
            << ",\"antenna_height_m\":" << station.antenna_height_m;
}

void print_legacy(const rtcm::LegacyObservations& legacy) {
  std::cout << ",\"message_kind\":\"legacy_observations\""
            << ",\"system\":\"" << (legacy.glonass ? "GLONASS" : "GPS") << "\""
            << ",\"station_id\":" << legacy.station_id
            << ",\"epoch_raw\":" << legacy.epoch_raw
            << ",\"synchronous\":" << (legacy.synchronous_gnss ? "true" : "false")
            << ",\"satellite_count\":"
            << static_cast<unsigned>(legacy.satellite_count)
            << ",\"satellites\":[";
  for (unsigned i = 0; i < legacy.satellite_count; ++i) {
    const rtcm::LegacyObservation& sat = legacy.satellites[i];
    if (i != 0U) {
      std::cout << ',';
    }
    std::cout << "{\"id\":" << static_cast<unsigned>(sat.satellite_id)
              << ",\"frequency_channel\":"
              << static_cast<unsigned>(sat.frequency_channel)
              << ",\"l1_code\":" << static_cast<unsigned>(sat.l1_code_indicator)
              << ",\"l2_code\":" << static_cast<unsigned>(sat.l2_code_indicator)
              << ",\"l1_pseudorange_raw\":" << sat.l1_pseudorange_raw
              << ",\"l1_phase_delta_raw\":" << sat.l1_phase_range_delta_raw
              << ",\"l1_lock_raw\":"
              << static_cast<unsigned>(sat.l1_lock_time_indicator)
              << ",\"l1_ambiguity_raw\":"
              << static_cast<unsigned>(sat.l1_pseudorange_ambiguity)
              << ",\"l1_cnr_raw\":" << static_cast<unsigned>(sat.l1_cnr_raw)
              << ",\"l2_pseudorange_delta_raw\":"
              << sat.l2_pseudorange_delta_raw
              << ",\"l2_phase_delta_raw\":" << sat.l2_phase_range_delta_raw
              << ",\"l2_lock_raw\":"
              << static_cast<unsigned>(sat.l2_lock_time_indicator)
              << ",\"l2_ambiguity_raw\":"
              << static_cast<unsigned>(sat.l2_pseudorange_ambiguity)
              << ",\"l2_cnr_raw\":" << static_cast<unsigned>(sat.l2_cnr_raw)
              << '}';
  }
  std::cout << ']';
}

void print_msm(const rtcm::MsmObservations& msm) {
  std::cout << ",\"message_kind\":\"msm_observations\""
            << ",\"constellation\":\"" << rtcm::to_string(msm.constellation)
            << "\",\"msm_type\":" << static_cast<unsigned>(msm.msm_type)
            << ",\"station_id\":" << msm.station_id
            << ",\"epoch_raw\":" << msm.epoch_raw
            << ",\"multiple_message\":"
            << (msm.multiple_message ? "true" : "false")
            << ",\"iods\":" << static_cast<unsigned>(msm.iods)
            << ",\"satellite_mask\":\"" << std::hex << msm.satellite_mask
            << "\",\"signal_mask\":\"" << msm.signal_mask
            << "\",\"cell_mask\":\"" << msm.cell_mask
            << "\",\"cell_mask_width\":"
            << static_cast<unsigned>(msm.cell_mask_width)
            << std::dec
            << ",\"satellite_count\":"
            << static_cast<unsigned>(msm.satellite_count)
            << ",\"signal_count\":" << static_cast<unsigned>(msm.signal_count)
            << ",\"cell_count\":" << static_cast<unsigned>(msm.cell_count)
            << ",\"satellites\":[";
  for (unsigned i = 0; i < msm.satellite_count; ++i) {
    const rtcm::MsmSatellite& sat = msm.satellites[i];
    if (i != 0U) {
      std::cout << ',';
    }
    std::cout << "{\"id\":" << static_cast<unsigned>(sat.satellite_id)
              << ",\"rough_range_integer\":"
              << static_cast<unsigned>(sat.rough_range_integer_raw)
              << ",\"extended_info\":"
              << static_cast<unsigned>(sat.extended_info_raw)
              << ",\"rough_range_modulo\":"
              << static_cast<unsigned>(sat.rough_range_modulo_raw)
              << ",\"rough_phase_rate_raw\":" << sat.rough_phase_rate_raw
              << ",\"rough_range_ms\":" << sat.rough_range_ms << '}';
  }
  std::cout << "],\"cells\":[";
  for (unsigned i = 0; i < msm.cell_count; ++i) {
    const rtcm::MsmCell& cell = msm.cells[i];
    if (i != 0U) {
      std::cout << ',';
    }
    std::cout << "{\"index\":" << static_cast<unsigned>(cell.cell_index)
              << ",\"satellite_index\":"
              << static_cast<unsigned>(cell.satellite_index)
              << ",\"satellite_id\":" << static_cast<unsigned>(cell.satellite_id)
              << ",\"signal_id\":" << static_cast<unsigned>(cell.signal_id)
              << ",\"fine_pseudorange_raw\":"
              << cell.fine_pseudorange_raw
              << ",\"fine_phase_range_raw\":" << cell.fine_phase_range_raw
              << ",\"lock_raw\":"
              << static_cast<unsigned>(cell.lock_time_indicator_raw)
              << ",\"half_cycle\":"
              << (cell.half_cycle_ambiguity ? "true" : "false")
              << ",\"cnr_raw\":" << static_cast<unsigned>(cell.cnr_raw)
              << ",\"fine_phase_rate_raw\":" << cell.fine_phase_rate_raw
              << ",\"pseudorange_valid\":"
              << (cell.pseudorange_valid ? "true" : "false")
              << ",\"phase_valid\":" << (cell.phase_valid ? "true" : "false")
              << ",\"pseudorange_m\":" << cell.pseudorange_m
              << ",\"phase_range_m\":" << cell.phase_range_m
              << ",\"cnr_db_hz\":" << cell.cnr_db_hz << '}';
  }
  std::cout << ']';
}

void print_event(const rtcm::Event& event) {
  std::cout << '{';
  print_common(event);
  if (event.kind == rtcm::EventKind::Message) {
    std::cout << ",\"message_number\":" << event.message_number;
    if (std::holds_alternative<rtcm::StationCoordinates>(event.data)) {
      print_station(std::get<rtcm::StationCoordinates>(event.data));
    } else if (std::holds_alternative<rtcm::LegacyObservations>(event.data)) {
      print_legacy(std::get<rtcm::LegacyObservations>(event.data));
    } else if (std::holds_alternative<rtcm::MsmObservations>(event.data)) {
      print_msm(std::get<rtcm::MsmObservations>(event.data));
    } else if (std::holds_alternative<rtcm::UnknownSummary>(event.data)) {
      const rtcm::UnknownSummary& summary =
          std::get<rtcm::UnknownSummary>(event.data);
      std::cout << ",\"message_kind\":\"unknown\""
                << ",\"prefix\":\"";
      for (unsigned i = 0; i < summary.prefix_length; ++i) {
        std::cout << std::hex << std::setw(2) << std::setfill('0')
                  << static_cast<unsigned>(summary.payload_prefix[i]);
      }
      std::cout << std::dec << std::setfill(' ') << "\"";
    }
  } else if (event.kind == rtcm::EventKind::CrcMismatch) {
    std::cout << ",\"expected_crc\":" << event.expected_crc
              << ",\"actual_crc\":" << event.actual_crc;
  } else if (event.kind == rtcm::EventKind::FieldOutOfBounds) {
    std::cout << ",\"field\":\"" << event.field << "\""
              << ",\"field_relative_bit\":" << event.field_relative_bit
              << ",\"required_bits\":" << event.required_bits
              << ",\"available_bits\":" << event.available_bits;
  } else if (event.kind == rtcm::EventKind::TruncatedFrame) {
    std::cout << ",\"bytes_received\":" << event.bytes_received
              << ",\"required_bytes\":" << event.required_bytes;
  } else if (event.kind == rtcm::EventKind::ReservedBitsNonZero) {
    std::cout << ",\"field\":\"" << event.field << "\"";
  }
  std::cout << "}\n";
}

}  // namespace

int main(int argc, char** argv) {
  std::string path;
  std::size_t chunk_size = 64U * 1024U;

  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--chunk" && i + 1 < argc) {
      chunk_size = static_cast<std::size_t>(std::stoull(argv[++i]));
      if (chunk_size == 0U) {
        std::cerr << "--chunk must be greater than zero\n";
        return 2;
      }
    } else if (arg == "-h" || arg == "--help") {
      std::cout << "usage: rtcm_audit [--chunk BYTES] [FILE]\n"
                   "Reads FILE or stdin and emits one JSON object per event.\n";
      return 0;
    } else if (!arg.empty() && arg[0] != '-') {
      path = std::move(arg);
    } else {
      std::cerr << "unknown argument: " << arg << '\n';
      return 2;
    }
  }

  rtcm::Decoder decoder([](const rtcm::Event& event) { print_event(event); });
  std::ifstream file;
  if (!path.empty()) {
    file.open(path, std::ios::binary);
    if (!file) {
      std::cerr << "cannot open " << path << '\n';
      return 2;
    }
  }
  std::istream& input = path.empty() ? std::cin : file;

  std::vector<std::uint8_t> chunk(chunk_size);
  while (input) {
    input.read(reinterpret_cast<char*>(chunk.data()),
               static_cast<std::streamsize>(chunk.size()));
    const std::streamsize got = input.gcount();
    if (got > 0) {
      decoder.feed(std::span<const std::uint8_t>(
          chunk.data(), static_cast<std::size_t>(got)));
    }
  }
  decoder.finish();
  return 0;
}
