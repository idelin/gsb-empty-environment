#include "srdo_guard/srdo_validator.hpp"

#include <algorithm>
#include <utility>

namespace srdo_guard {
namespace {

constexpr std::size_t kNpos = static_cast<std::size_t>(-1);

void appendBytes(std::vector<std::uint8_t>& output,
                 const std::uint8_t* bytes,
                 std::size_t length) {
  output.insert(output.end(), bytes, bytes + length);
}

void appendU8(std::vector<std::uint8_t>& output, std::uint8_t value) {
  output.push_back(value);
}

void appendU16(std::vector<std::uint8_t>& output,
               std::uint16_t value,
               ByteOrder byte_order) {
  if (byte_order == ByteOrder::LittleEndian) {
    appendU8(output, static_cast<std::uint8_t>(value & 0x00FFU));
    appendU8(output, static_cast<std::uint8_t>((value >> 8) & 0x00FFU));
  } else {
    appendU8(output, static_cast<std::uint8_t>((value >> 8) & 0x00FFU));
    appendU8(output, static_cast<std::uint8_t>(value & 0x00FFU));
  }
}

void appendU32(std::vector<std::uint8_t>& output,
               std::uint32_t value,
               ByteOrder byte_order) {
  if (byte_order == ByteOrder::LittleEndian) {
    appendU8(output, static_cast<std::uint8_t>(value & 0x000000FFU));
    appendU8(output, static_cast<std::uint8_t>((value >> 8) & 0x000000FFU));
    appendU8(output, static_cast<std::uint8_t>((value >> 16) & 0x000000FFU));
    appendU8(output, static_cast<std::uint8_t>((value >> 24) & 0x000000FFU));
  } else {
    appendU8(output, static_cast<std::uint8_t>((value >> 24) & 0x000000FFU));
    appendU8(output, static_cast<std::uint8_t>((value >> 16) & 0x000000FFU));
    appendU8(output, static_cast<std::uint8_t>((value >> 8) & 0x000000FFU));
    appendU8(output, static_cast<std::uint8_t>(value & 0x000000FFU));
  }
}

std::uint32_t mappingWord(const MappingEntry& entry) {
  return (static_cast<std::uint32_t>(entry.object_index) << 16) |
         (static_cast<std::uint32_t>(entry.subindex) << 8) |
         static_cast<std::uint32_t>(entry.bit_length);
}

std::uint64_t sctWindowUs(const ChannelConfig& config) noexcept {
  return static_cast<std::uint64_t>(config.sct_ms) *
         kMicrosecondsPerMillisecond;
}

std::uint64_t srvtWindowUs(const ChannelConfig& config) noexcept {
  return static_cast<std::uint64_t>(config.srvt_ms) *
         kMicrosecondsPerMillisecond;
}

bool cobIdBelongsToPair(std::uint16_t cob_id,
                        std::uint16_t cob_id1,
                        std::uint16_t cob_id2) noexcept {
  return cob_id == cob_id1 || cob_id == cob_id2;
}

}  // namespace

bool ActivationReport::allActivated() const {
  return !channels.empty() &&
         std::all_of(channels.begin(), channels.end(),
                     [](const ActivationResult& result) {
                       return result.activated;
                     });
}

std::uint16_t crc16CcittFalse(const std::uint8_t* data,
                              std::size_t length,
                              std::uint16_t initial) noexcept {
  std::uint16_t crc = initial;
  for (std::size_t index = 0; index < length; ++index) {
    crc = static_cast<std::uint16_t>(crc ^
                                     (static_cast<std::uint16_t>(data[index]) << 8));
    for (int bit = 0; bit < 8; ++bit) {
      if ((crc & 0x8000U) != 0) {
        crc = static_cast<std::uint16_t>((crc << 1) ^ 0x1021U);
      } else {
        crc = static_cast<std::uint16_t>(crc << 1);
      }
    }
  }
  return crc;
}

std::uint16_t crc16CcittFalse(const std::vector<std::uint8_t>& data,
                              std::uint16_t initial) noexcept {
  if (data.empty()) {
    return crc16CcittFalse(nullptr, 0, initial);
  }
  return crc16CcittFalse(data.data(), data.size(), initial);
}

std::vector<std::uint8_t> encodeChannelConfiguration(
    const ChannelConfig& config, ByteOrder byte_order) {
  std::vector<std::uint8_t> image;
  image.reserve(48U + config.mapping.size() * 5U);

  const std::uint8_t magic[4] = {'S', 'R', 'D', 'O'};
  appendBytes(image, magic, sizeof(magic));
  appendU8(image, 1U);
  appendU8(image, config.channel_number);
  appendU16(image, config.communication_index, byte_order);

  appendU8(image, 0U);
  appendU8(image, 6U);
  appendU8(image, 1U);
  appendU8(image, static_cast<std::uint8_t>(config.direction));
  appendU8(image, 2U);
  appendU16(image, config.sct_ms, byte_order);
  appendU8(image, 3U);
  appendU8(image, config.srvt_ms);
  appendU8(image, 4U);
  appendU8(image, config.transmission_type);
  appendU8(image, 5U);
  appendU32(image, config.cob_id1, byte_order);
  appendU8(image, 6U);
  appendU32(image, config.cob_id2, byte_order);
  appendU8(image, config.expected_dlc);

  appendU16(image, config.mapping_index, byte_order);
  appendU8(image, static_cast<std::uint8_t>(config.mapping.size()));
  for (std::size_t index = 0; index < config.mapping.size(); ++index) {
    appendU8(image, static_cast<std::uint8_t>(index + 1U));
    appendU32(image, mappingWord(config.mapping[index]), byte_order);
  }

  return image;
}

std::uint16_t calculateChannelSignature(const ChannelConfig& config,
                                        ByteOrder byte_order) {
  const std::vector<std::uint8_t> image =
      encodeChannelConfiguration(config, byte_order);
  return crc16CcittFalse(image);
}

std::uint16_t calculateTableSignature(const std::vector<ChannelConfig>& configs,
                                      ByteOrder byte_order) {
  std::vector<std::uint8_t> image;
  appendU16(image, static_cast<std::uint16_t>(configs.size()), byte_order);
  std::uint16_t crc = 0xFFFFU;
  for (const ChannelConfig& config : configs) {
    const std::vector<std::uint8_t> channel_image =
        encodeChannelConfiguration(config, byte_order);
    crc = crc16CcittFalse(channel_image.data(), channel_image.size(), crc);
  }
  return crc;
}

bool verifyChannelSignature(const ChannelConfig& config,
                            std::uint16_t expected_signature,
                            ByteOrder byte_order) {
  return calculateChannelSignature(config, byte_order) == expected_signature;
}

bool isValidSrdoCobPair(std::uint16_t cob_id1,
                        std::uint16_t cob_id2) noexcept {
  return cob_id1 >= kSrdoCobIdFirstMin && cob_id1 <= kSrdoCobIdPrimaryMax &&
         (cob_id1 & 0x0001U) != 0 && cob_id2 == static_cast<std::uint16_t>(cob_id1 + 1U) &&
         cob_id2 >= kSrdoCobIdFirstMin && cob_id2 <= kSrdoCobIdLastMax;
}

bool validateChannelConfig(const ChannelConfig& config,
                           std::string* error_message) {
  auto fail = [&](const std::string& message) -> bool {
    if (error_message != nullptr) {
      *error_message = message;
    }
    return false;
  };

  if (config.channel_number < 1U || config.channel_number > 64U) {
    return fail("channel_number must be in [1, 64]");
  }
  if (static_cast<std::uint8_t>(config.direction) >
      static_cast<std::uint8_t>(Direction::Receive)) {
    return fail("direction is not Off, Transmit, or Receive");
  }
  if (config.communication_index < kSrdoCommunicationObjectBase + 1U ||
      config.communication_index > 0x1340U) {
    return fail("communication_index must be in [0x1301, 0x1340]");
  }
  if (config.mapping_index < kSrdoMappingObjectBase + 1U ||
      config.mapping_index > 0x13C0U) {
    return fail("mapping_index must be in [0x1381, 0x13C0]");
  }
  if (!isValidSrdoCobPair(config.cob_id1, config.cob_id2)) {
    return fail("COB-ID1 must be an odd id in [0x101, 0x17F] and COB-ID2 must be COB-ID1 + 1 in [0x102, 0x180]");
  }
  if (config.sct_ms == 0U) {
    return fail("sct_ms must be non-zero");
  }
  if (config.srvt_ms == 0U) {
    return fail("srvt_ms must be non-zero");
  }
  if (config.expected_dlc > kMaxClassicCanDlc) {
    return fail("expected_dlc must be in [0, 8]");
  }

  std::size_t mapped_bit_count = 0;
  for (const MappingEntry& entry : config.mapping) {
    if (entry.bit_length == 0U || entry.bit_length > 64U) {
      return fail("mapping bit_length must be in [1, 64]");
    }
    mapped_bit_count += entry.bit_length;
    if (mapped_bit_count > 64U) {
      return fail("mapping bit length exceeds 64 bits");
    }
  }
  if (!config.mapping.empty() &&
      mapped_bit_count != static_cast<std::size_t>(config.expected_dlc) * 8U) {
    return fail("mapping bit length must equal expected_dlc * 8");
  }

  return true;
}

std::vector<std::string> validateConfigurationTable(
    const std::vector<ChannelConfig>& configs) {
  std::vector<std::string> errors;

  for (std::size_t index = 0; index < configs.size(); ++index) {
    std::string channel_error;
    if (!validateChannelConfig(configs[index], &channel_error)) {
      errors.push_back("channel " + std::to_string(index) + " (" +
                       std::to_string(configs[index].channel_number) + "): " +
                       channel_error);
    }
  }

  for (std::size_t left = 0; left < configs.size(); ++left) {
    for (std::size_t right = left + 1; right < configs.size(); ++right) {
      const ChannelConfig& first = configs[left];
      const ChannelConfig& second = configs[right];
      if (first.channel_number == second.channel_number ||
          first.communication_index == second.communication_index ||
          first.mapping_index == second.mapping_index) {
        errors.push_back("channels " + std::to_string(left) + " and " +
                         std::to_string(right) + " duplicate dictionary coordinates");
      }
      if (cobIdBelongsToPair(first.cob_id1, second.cob_id1, second.cob_id2) ||
          cobIdBelongsToPair(first.cob_id2, second.cob_id1, second.cob_id2)) {
        errors.push_back("channels " + std::to_string(left) + " and " +
                         std::to_string(right) + " share a COB-ID");
      }
    }
  }

  return errors;
}

ChannelConfig makeStandardChannel(std::uint8_t channel_number,
                                  Direction direction,
                                  std::uint8_t expected_dlc,
                                  std::vector<MappingEntry> mapping,
                                  std::uint16_t sct_ms,
                                  std::uint8_t srvt_ms) {
  ChannelConfig config;
  config.channel_number = channel_number;
  config.direction = direction;
  config.communication_index = static_cast<std::uint16_t>(
      kSrdoCommunicationObjectBase + channel_number);
  config.mapping_index = static_cast<std::uint16_t>(
      kSrdoMappingObjectBase + channel_number);
  config.sct_ms = sct_ms;
  config.srvt_ms = srvt_ms;
  config.cob_id1 = static_cast<std::uint16_t>(
      kSrdoCobIdFirstMin + 2U * static_cast<unsigned>(channel_number - 1U));
  config.cob_id2 = static_cast<std::uint16_t>(config.cob_id1 + 1U);
  config.expected_dlc = expected_dlc;
  config.mapping = std::move(mapping);
  return config;
}

std::vector<MappingEntry> makeByteMapping(std::uint16_t object_index,
                                          std::uint8_t subindex,
                                          std::uint8_t dlc) {
  return {{object_index, subindex, static_cast<std::uint8_t>(dlc * 8U)}};
}

SrdoGuard::SrdoGuard(std::vector<ChannelConfig> configs)
    : configs_(std::move(configs)),
      runtimes_(configs_.size()),
      configuration_errors_(validateConfigurationTable(configs_)),
      configuration_table_valid_(configuration_errors_.empty()) {
  for (std::size_t index = 0; index < configs_.size(); ++index) {
    std::string error;
    if (!validateChannelConfig(configs_[index], &error)) {
      runtimes_[index].status = ChannelStatus::SafeFault;
      runtimes_[index].fault = FaultCode::InvalidConfiguration;
      runtimes_[index].fault_count = 1;
    }
  }
}

bool SrdoGuard::configurationValid() const noexcept {
  return configuration_table_valid_;
}

const std::vector<std::string>& SrdoGuard::configurationErrors() const noexcept {
  return configuration_errors_;
}

std::size_t SrdoGuard::size() const noexcept {
  return configs_.size();
}

const ChannelConfig& SrdoGuard::config(std::size_t channel_index) const {
  return configs_.at(channel_index);
}

const ChannelRuntime& SrdoGuard::runtime(std::size_t channel_index) const {
  return runtimes_.at(channel_index);
}

ActivationReport SrdoGuard::activateAll(const SignatureBlock& signatures) {
  ActivationReport report;
  report.config_valid_flag_ok =
      signatures.config_valid_13fe == kConfigValidMagic;
  report.signature_block_complete =
      signatures.signatures_13ff.size() == configs_.size();
  report.channels.reserve(configs_.size());

  if (!report.config_valid_flag_ok) {
    for (std::size_t index = 0; index < configs_.size(); ++index) {
      ActivationResult result;
      result.channel_index = index;
      result.expected_signature =
          index < signatures.signatures_13ff.size()
              ? signatures.signatures_13ff[index]
              : 0;
      result.fault = FaultCode::SignatureBlockInvalid;
      auto& runtime = runtimes_[index];
      runtime.activated = false;
      runtime.status = ChannelStatus::SafeFault;
      runtime.fault = FaultCode::SignatureBlockInvalid;
      runtime.fault_timestamp_us = 0;
      ++runtime.fault_count;
      report.channels.push_back(result);
    }
    return report;
  }

  for (std::size_t index = 0; index < configs_.size(); ++index) {
    if (index >= signatures.signatures_13ff.size()) {
      ActivationResult result;
      result.channel_index = index;
      result.fault = FaultCode::SignatureBlockInvalid;
      auto& runtime = runtimes_[index];
      runtime.activated = false;
      runtime.status = ChannelStatus::SafeFault;
      runtime.fault = FaultCode::SignatureBlockInvalid;
      ++runtime.fault_count;
      report.channels.push_back(result);
    } else {
      report.channels.push_back(activateChannel(
          index, signatures.signatures_13ff[index], signatures.byte_order));
    }
  }
  return report;
}

ActivationResult SrdoGuard::activateChannel(std::size_t channel_index,
                                             std::uint16_t expected_signature,
                                             ByteOrder byte_order) {
  ActivationResult result;
  result.channel_index = channel_index;
  result.expected_signature = expected_signature;

  if (channel_index >= configs_.size()) {
    result.fault = FaultCode::InvalidConfiguration;
    return result;
  }

  const ChannelConfig& config = configs_[channel_index];
  ChannelRuntime& runtime = runtimes_[channel_index];

  std::string error;
  if (!validateChannelConfig(config, &error)) {
    runtime.activated = false;
    runtime.status = ChannelStatus::SafeFault;
    runtime.fault = FaultCode::InvalidConfiguration;
    ++runtime.fault_count;
    result.fault = FaultCode::InvalidConfiguration;
    return result;
  }

  result.calculated_signature =
      calculateChannelSignature(config, byte_order);
  if (result.calculated_signature != expected_signature) {
    runtime.activated = false;
    runtime.status = ChannelStatus::SafeFault;
    runtime.fault = FaultCode::SignatureMismatch;
    runtime.last_output.reset();
    ++runtime.fault_count;
    result.fault = FaultCode::SignatureMismatch;
    return result;
  }

  runtime = ChannelRuntime{};
  runtime.activated = true;
  runtime.status = ChannelStatus::Idle;
  result.activated = true;
  result.fault = FaultCode::None;
  return result;
}

FrameReport SrdoGuard::makeReport(FrameKind kind,
                                  std::size_t channel_index,
                                  FaultCode fault) const {
  FrameReport report;
  report.kind = kind;
  report.channel_index = channel_index;
  report.fault = fault;
  if (channel_index != kNpos && channel_index < runtimes_.size()) {
    report.channel_status = runtimes_[channel_index].status;
  }
  return report;
}

void SrdoGuard::enterSafeFault(std::size_t channel_index,
                               FaultCode fault,
                               std::uint64_t timestamp_us) {
  ChannelRuntime& runtime = runtimes_[channel_index];
  runtime.status = ChannelStatus::SafeFault;
  runtime.fault = fault;
  runtime.fault_timestamp_us = timestamp_us;
  runtime.last_output.reset();
  ++runtime.fault_count;
}

FrameReport SrdoGuard::rejectFrame(std::size_t channel_index,
                                   FaultCode fault,
                                   std::uint64_t timestamp_us) {
  enterSafeFault(channel_index, fault, timestamp_us);
  return makeReport(FrameKind::Rejected, channel_index, fault);
}

FrameReport SrdoGuard::processFrame(const Frame& frame) {
  std::size_t channel_index = kNpos;
  bool frame_is_primary = false;

  for (std::size_t index = 0; index < configs_.size(); ++index) {
    const ChannelConfig& config = configs_[index];
    if (frame.cob_id == config.cob_id1) {
      channel_index = index;
      frame_is_primary = true;
      break;
    }
    if (frame.cob_id == config.cob_id2) {
      channel_index = index;
      frame_is_primary = false;
      break;
    }
  }

  if (channel_index == kNpos) {
    return makeReport(FrameKind::Ignored, kNpos, FaultCode::None);
  }

  const ChannelConfig& config = configs_[channel_index];
  ChannelRuntime& runtime = runtimes_[channel_index];

  if (runtime.status == ChannelStatus::SafeFault) {
    return makeReport(FrameKind::Rejected, channel_index, runtime.fault);
  }

  std::string config_error;
  if (!configuration_table_valid_ || !validateChannelConfig(config, &config_error)) {
    return rejectFrame(channel_index, FaultCode::InvalidConfiguration,
                       frame.timestamp_us);
  }

  if (!runtime.activated) {
    return rejectFrame(channel_index, FaultCode::ConfigurationNotActivated,
                       frame.timestamp_us);
  }

  if (frame.dlc > kMaxClassicCanDlc) {
    return rejectFrame(channel_index, FaultCode::DlcMismatch,
                       frame.timestamp_us);
  }

  if (runtime.has_last_routed_timestamp &&
      frame.timestamp_us < runtime.last_routed_timestamp_us) {
    return rejectFrame(channel_index, FaultCode::TimestampRegression,
                       frame.timestamp_us);
  }
  runtime.last_routed_timestamp_us = frame.timestamp_us;
  runtime.has_last_routed_timestamp = true;

  if (frame_is_primary) {
    if (frame.dlc != config.expected_dlc) {
      return rejectFrame(channel_index, FaultCode::DlcMismatch,
                         frame.timestamp_us);
    }

    if (runtime.status == ChannelStatus::WaitingSecondary) {
      return rejectFrame(channel_index, FaultCode::DuplicatePrimary,
                          frame.timestamp_us);
    }

    if (runtime.status != ChannelStatus::Idle) {
      return rejectFrame(channel_index, FaultCode::InvalidConfiguration,
                         frame.timestamp_us);
    }

    if (runtime.successful_pairs > 0 && runtime.has_last_cycle_start) {
      if (frame.timestamp_us < runtime.last_cycle_start_us) {
        return rejectFrame(channel_index, FaultCode::TimestampRegression,
                           frame.timestamp_us);
      }
      const std::uint64_t cycle_elapsed_us =
          frame.timestamp_us - runtime.last_cycle_start_us;
      if (cycle_elapsed_us > sctWindowUs(config)) {
        return rejectFrame(channel_index, FaultCode::SctExpired,
                           frame.timestamp_us);
      }
    }

    runtime.status = ChannelStatus::WaitingSecondary;
    runtime.primary_timestamp_us = frame.timestamp_us;
    runtime.primary_dlc = frame.dlc;
    runtime.primary_data = frame.data;
    return makeReport(FrameKind::PrimaryAccepted, channel_index,
                      FaultCode::None);
  }

  if (runtime.status != ChannelStatus::WaitingSecondary) {
    return rejectFrame(channel_index, FaultCode::OrphanSecondary,
                       frame.timestamp_us);
  }

  if (frame.dlc != config.expected_dlc) {
    return rejectFrame(channel_index, FaultCode::DlcMismatch,
                       frame.timestamp_us);
  }

  if (frame.timestamp_us < runtime.primary_timestamp_us) {
    return rejectFrame(channel_index, FaultCode::TimestampRegression,
                       frame.timestamp_us);
  }

  const std::uint64_t validation_elapsed_us =
      frame.timestamp_us - runtime.primary_timestamp_us;
  if (validation_elapsed_us > srvtWindowUs(config)) {
    return rejectFrame(channel_index, FaultCode::SrvtTimeout,
                        frame.timestamp_us);
  }

  for (std::uint8_t byte_index = 0; byte_index < frame.dlc; ++byte_index) {
    if (static_cast<std::uint8_t>(
            runtime.primary_data[byte_index] ^ frame.data[byte_index]) !=
        0xFFU) {
      return rejectFrame(channel_index, FaultCode::InversionMismatch,
                         frame.timestamp_us);
    }
  }

  if (runtime.successful_pairs > 0 && runtime.has_last_success) {
    if (frame.timestamp_us < runtime.last_validated_at_us) {
      return rejectFrame(channel_index, FaultCode::TimestampRegression,
                         frame.timestamp_us);
    }
    const std::uint64_t completed_interval_us =
        frame.timestamp_us - runtime.last_validated_at_us;
    if (completed_interval_us > sctWindowUs(config)) {
      return rejectFrame(channel_index, FaultCode::SctExpired,
                         frame.timestamp_us);
    }
  }

  PairOutput output{};
  output.channel_index = channel_index;
  output.cycle_start_us = runtime.primary_timestamp_us;
  output.validated_at_us = frame.timestamp_us;
  output.dlc = frame.dlc;
  output.primary_data = runtime.primary_data;
  output.pair_sequence = runtime.successful_pairs + 1U;

  runtime.successful_pairs = output.pair_sequence;
  runtime.has_last_cycle_start = true;
  runtime.last_cycle_start_us = runtime.primary_timestamp_us;
  runtime.has_last_success = true;
  runtime.last_validated_at_us = frame.timestamp_us;
  runtime.last_output = output;
  runtime.status = ChannelStatus::Idle;

  FrameReport report = makeReport(FrameKind::PairVerified, channel_index,
                                  FaultCode::None);
  report.output = output;
  return report;
}

std::vector<TimeoutEvent> SrdoGuard::checkTimeouts(std::uint64_t now_us) {
  std::vector<TimeoutEvent> events;

  for (std::size_t index = 0; index < configs_.size(); ++index) {
    const ChannelConfig& config = configs_[index];
    ChannelRuntime& runtime = runtimes_[index];

    if (runtime.status == ChannelStatus::WaitingSecondary) {
      if (now_us < runtime.primary_timestamp_us) {
        enterSafeFault(index, FaultCode::TimestampRegression, now_us);
        events.push_back({index, now_us, FaultCode::TimestampRegression});
      } else if (now_us - runtime.primary_timestamp_us > srvtWindowUs(config)) {
        enterSafeFault(index, FaultCode::SrvtTimeout, now_us);
        events.push_back({index, now_us, FaultCode::SrvtTimeout});
      }
    } else if (runtime.status == ChannelStatus::Idle &&
               runtime.successful_pairs > 0 &&
               runtime.has_last_cycle_start) {
      if (now_us < runtime.last_cycle_start_us) {
        enterSafeFault(index, FaultCode::TimestampRegression, now_us);
        events.push_back({index, now_us, FaultCode::TimestampRegression});
      } else if (now_us - runtime.last_cycle_start_us > sctWindowUs(config)) {
        enterSafeFault(index, FaultCode::SctExpired, now_us);
        events.push_back({index, now_us, FaultCode::SctExpired});
      }
    }
  }

  return events;
}

void SrdoGuard::resetChannel(std::size_t channel_index) {
  if (channel_index >= runtimes_.size()) {
    return;
  }
  const bool activated = runtimes_[channel_index].activated;
  runtimes_[channel_index] = ChannelRuntime{};
  runtimes_[channel_index].activated = activated;
  runtimes_[channel_index].status =
      activated ? ChannelStatus::Idle : ChannelStatus::Inactive;
}

void SrdoGuard::resetAll() {
  for (std::size_t index = 0; index < runtimes_.size(); ++index) {
    resetChannel(index);
  }
}

std::optional<PairOutput> SrdoGuard::latestOutput(
    std::size_t channel_index) const {
  return runtimes_.at(channel_index).last_output;
}

}  // namespace srdo_guard
