#ifndef SRDO_GUARD_SRDO_VALIDATOR_HPP
#define SRDO_GUARD_SRDO_VALIDATOR_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace srdo_guard {

inline constexpr std::uint16_t kSrdoCobIdFirstMin = 0x0101U;
inline constexpr std::uint16_t kSrdoCobIdPrimaryMax = 0x017FU;
inline constexpr std::uint16_t kSrdoCobIdLastMax = 0x0180U;
inline constexpr std::uint16_t kSrdoCommunicationObjectBase = 0x1300U;
inline constexpr std::uint16_t kSrdoMappingObjectBase = 0x1380U;
inline constexpr std::uint16_t kConfigValidObject = 0x13FEU;
inline constexpr std::uint16_t kSafetySignatureObject = 0x13FFU;
inline constexpr std::uint8_t kConfigValidMagic = 0xA5U;
inline constexpr std::uint8_t kMaxClassicCanDlc = 8U;
inline constexpr std::uint64_t kMicrosecondsPerMillisecond = 1000ULL;

enum class Direction : std::uint8_t {
  Off = 0,
  Transmit = 1,
  Receive = 2,
};

enum class ByteOrder : std::uint8_t {
  LittleEndian,
  BigEndian,
};

enum class ChannelStatus : std::uint8_t {
  Inactive,
  Idle,
  WaitingSecondary,
  SafeFault,
};

enum class FaultCode : std::uint16_t {
  None = 0,
  InvalidConfiguration = 1,
  SignatureMismatch = 2,
  ConfigurationNotActivated = 3,
  OrphanSecondary = 4,
  DlcMismatch = 5,
  InversionMismatch = 6,
  SrvtTimeout = 7,
  DuplicatePrimary = 8,
  TimestampRegression = 9,
  SctExpired = 10,
  SignatureBlockInvalid = 11,
};

enum class FrameKind : std::uint8_t {
  Ignored,
  PrimaryAccepted,
  PairVerified,
  Rejected,
};

struct MappingEntry {
  std::uint16_t object_index = 0;
  std::uint8_t subindex = 0;
  std::uint8_t bit_length = 0;
};

struct ChannelConfig {
  std::uint8_t channel_number = 1;
  Direction direction = Direction::Receive;
  std::uint16_t communication_index = 0x1301U;
  std::uint16_t mapping_index = 0x1381U;
  std::uint16_t sct_ms = 100U;
  std::uint8_t srvt_ms = 20U;
  std::uint8_t transmission_type = 0xFEU;
  std::uint16_t cob_id1 = 0x0101U;
  std::uint16_t cob_id2 = 0x0102U;
  std::uint8_t expected_dlc = 4U;
  std::vector<MappingEntry> mapping;
};

struct Frame {
  std::uint32_t cob_id = 0;
  std::uint64_t timestamp_us = 0;
  std::uint8_t dlc = 0;
  std::array<std::uint8_t, kMaxClassicCanDlc> data{};
};

struct PairOutput {
  std::size_t channel_index = 0;
  std::uint64_t cycle_start_us = 0;
  std::uint64_t validated_at_us = 0;
  std::uint8_t dlc = 0;
  std::array<std::uint8_t, kMaxClassicCanDlc> primary_data{};
  std::uint64_t pair_sequence = 0;
};

struct FrameReport {
  FrameKind kind = FrameKind::Ignored;
  std::size_t channel_index = static_cast<std::size_t>(-1);
  FaultCode fault = FaultCode::None;
  ChannelStatus channel_status = ChannelStatus::Inactive;
  std::optional<PairOutput> output;
};

struct ActivationResult {
  std::size_t channel_index = static_cast<std::size_t>(-1);
  bool activated = false;
  std::uint16_t calculated_signature = 0;
  std::uint16_t expected_signature = 0;
  FaultCode fault = FaultCode::None;
};

struct SignatureBlock {
  std::uint8_t config_valid_13fe = kConfigValidMagic;
  ByteOrder byte_order = ByteOrder::LittleEndian;
  std::vector<std::uint16_t> signatures_13ff;
};

struct ActivationReport {
  bool config_valid_flag_ok = false;
  bool signature_block_complete = false;
  std::vector<ActivationResult> channels;

  bool allActivated() const;
};

struct TimeoutEvent {
  std::size_t channel_index = static_cast<std::size_t>(-1);
  std::uint64_t at_us = 0;
  FaultCode fault = FaultCode::None;
};

struct ChannelRuntime {
  bool activated = false;
  ChannelStatus status = ChannelStatus::Inactive;
  FaultCode fault = FaultCode::None;
  std::uint64_t fault_timestamp_us = 0;
  std::uint64_t primary_timestamp_us = 0;
  std::uint8_t primary_dlc = 0;
  std::array<std::uint8_t, kMaxClassicCanDlc> primary_data{};
  bool has_last_routed_timestamp = false;
  std::uint64_t last_routed_timestamp_us = 0;
  bool has_last_cycle_start = false;
  std::uint64_t last_cycle_start_us = 0;
  bool has_last_success = false;
  std::uint64_t last_validated_at_us = 0;
  std::uint64_t successful_pairs = 0;
  std::uint64_t fault_count = 0;
  std::optional<PairOutput> last_output;
};

std::uint16_t crc16CcittFalse(const std::uint8_t* data,
                              std::size_t length,
                              std::uint16_t initial = 0xFFFFU) noexcept;

std::uint16_t crc16CcittFalse(const std::vector<std::uint8_t>& data,
                              std::uint16_t initial = 0xFFFFU) noexcept;

std::vector<std::uint8_t> encodeChannelConfiguration(
    const ChannelConfig& config, ByteOrder byte_order = ByteOrder::LittleEndian);

std::uint16_t calculateChannelSignature(
    const ChannelConfig& config, ByteOrder byte_order = ByteOrder::LittleEndian);

std::uint16_t calculateTableSignature(
    const std::vector<ChannelConfig>& configs,
    ByteOrder byte_order = ByteOrder::LittleEndian);

bool verifyChannelSignature(const ChannelConfig& config,
                            std::uint16_t expected_signature,
                            ByteOrder byte_order = ByteOrder::LittleEndian);

bool isValidSrdoCobPair(std::uint16_t cob_id1, std::uint16_t cob_id2) noexcept;

bool validateChannelConfig(const ChannelConfig& config,
                          std::string* error_message = nullptr);

std::vector<std::string> validateConfigurationTable(
    const std::vector<ChannelConfig>& configs);

ChannelConfig makeStandardChannel(std::uint8_t channel_number,
                                  Direction direction,
                                  std::uint8_t expected_dlc,
                                  std::vector<MappingEntry> mapping,
                                  std::uint16_t sct_ms = 100U,
                                  std::uint8_t srvt_ms = 20U);

std::vector<MappingEntry> makeByteMapping(std::uint16_t object_index,
                                          std::uint8_t subindex,
                                          std::uint8_t dlc);

class SrdoGuard {
 public:
  explicit SrdoGuard(std::vector<ChannelConfig> configs);

  bool configurationValid() const noexcept;
  const std::vector<std::string>& configurationErrors() const noexcept;
  std::size_t size() const noexcept;
  const ChannelConfig& config(std::size_t channel_index) const;
  const ChannelRuntime& runtime(std::size_t channel_index) const;

  ActivationReport activateAll(const SignatureBlock& signatures);
  ActivationResult activateChannel(
      std::size_t channel_index,
      std::uint16_t expected_signature,
      ByteOrder byte_order = ByteOrder::LittleEndian);

  FrameReport processFrame(const Frame& frame);
  std::vector<TimeoutEvent> checkTimeouts(std::uint64_t now_us);

  void resetChannel(std::size_t channel_index);
  void resetAll();
  std::optional<PairOutput> latestOutput(std::size_t channel_index) const;

 private:
  FrameReport makeReport(FrameKind kind,
                         std::size_t channel_index,
                         FaultCode fault) const;
  FrameReport rejectFrame(std::size_t channel_index,
                          FaultCode fault,
                          std::uint64_t timestamp_us);
  void enterSafeFault(std::size_t channel_index,
                      FaultCode fault,
                      std::uint64_t timestamp_us);

  std::vector<ChannelConfig> configs_;
  std::vector<ChannelRuntime> runtimes_;
  std::vector<std::string> configuration_errors_;
  bool configuration_table_valid_;
};

}  // namespace srdo_guard

#endif
