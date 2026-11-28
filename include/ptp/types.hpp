#ifndef PTP_TYPES_HPP
#define PTP_TYPES_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>

namespace ptp {

/// IEEE 1588 ClockIdentity: eight octets, most significant octet first.
struct ClockIdentity {
  std::array<std::uint8_t, 8> bytes{{0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U}};

  constexpr ClockIdentity() = default;

  static constexpr ClockIdentity from_u64(std::uint64_t value) {
    ClockIdentity id{};
    for (std::size_t i = 0; i < id.bytes.size(); ++i) {
      const unsigned shift = static_cast<unsigned>(8U * i);
      id.bytes[id.bytes.size() - 1U - i] =
          static_cast<std::uint8_t>((value >> shift) & 0xFFU);
    }
    return id;
  }

  friend constexpr bool operator==(const ClockIdentity& lhs,
                                   const ClockIdentity& rhs) {
    for (std::size_t i = 0; i < lhs.bytes.size(); ++i) {
      if (lhs.bytes[i] != rhs.bytes[i]) {
        return false;
      }
    }
    return true;
  }
  friend constexpr bool operator!=(const ClockIdentity& lhs,
                                   const ClockIdentity& rhs) {
    return !(lhs == rhs);
  }
  friend constexpr bool operator<(const ClockIdentity& lhs,
                                  const ClockIdentity& rhs) {
    for (std::size_t i = 0; i < lhs.bytes.size(); ++i) {
      if (lhs.bytes[i] != rhs.bytes[i]) {
        return lhs.bytes[i] < rhs.bytes[i];
      }
    }
    return false;
  }
  friend constexpr bool operator>(const ClockIdentity& lhs,
                                  const ClockIdentity& rhs) {
    return rhs < lhs;
  }
  friend constexpr bool operator<=(const ClockIdentity& lhs,
                                   const ClockIdentity& rhs) {
    return !(rhs < lhs);
  }
  friend constexpr bool operator>=(const ClockIdentity& lhs,
                                   const ClockIdentity& rhs) {
    return !(lhs < rhs);
  }
};

inline std::string to_string(const ClockIdentity& id) {
  static const char* hex = "0123456789abcdef";
  std::string out;
  out.reserve(16U);
  for (std::size_t i = 0; i < id.bytes.size(); ++i) {
    const std::uint8_t byte = id.bytes[i];
    out.push_back(hex[(byte >> 4U) & 0x0FU]);
    out.push_back(hex[byte & 0x0FU]);
  }
  return out;
}

/// IEEE 1588 PortIdentity: a ClockIdentity plus a 16-bit port number.
struct PortIdentity {
  ClockIdentity clockIdentity{};
  std::uint16_t portNumber{0U};

  constexpr PortIdentity() = default;
  constexpr PortIdentity(ClockIdentity clock, std::uint16_t port)
      : clockIdentity(clock), portNumber(port) {}

  friend constexpr bool operator==(const PortIdentity& lhs,
                                   const PortIdentity& rhs) {
    return lhs.clockIdentity == rhs.clockIdentity &&
           lhs.portNumber == rhs.portNumber;
  }
  friend constexpr bool operator!=(const PortIdentity& lhs,
                                   const PortIdentity& rhs) {
    return !(lhs == rhs);
  }
  friend constexpr bool operator<(const PortIdentity& lhs,
                                  const PortIdentity& rhs) {
    if (lhs.clockIdentity != rhs.clockIdentity) {
      return lhs.clockIdentity < rhs.clockIdentity;
    }
    return lhs.portNumber < rhs.portNumber;
  }
  friend constexpr bool operator>(const PortIdentity& lhs,
                                  const PortIdentity& rhs) {
    return rhs < lhs;
  }
  friend constexpr bool operator<=(const PortIdentity& lhs,
                                   const PortIdentity& rhs) {
    return !(rhs < lhs);
  }
  friend constexpr bool operator>=(const PortIdentity& lhs,
                                   const PortIdentity& rhs) {
    return !(lhs < rhs);
  }
};

inline std::string to_string(const PortIdentity& id) {
  std::ostringstream os;
  os << to_string(id.clockIdentity) << '-' << id.portNumber;
  return os.str();
}

/// IEEE 1588 ClockQuality (clause 7.6.2.4 / 13.5).
struct ClockQuality {
  std::uint8_t clockClass{248U};
  std::uint8_t clockAccuracy{0xFEU};
  std::uint16_t offsetScaledLogVariance{0xFFFFU};

  friend constexpr bool operator==(const ClockQuality& lhs,
                                   const ClockQuality& rhs) {
    return lhs.clockClass == rhs.clockClass &&
           lhs.clockAccuracy == rhs.clockAccuracy &&
           lhs.offsetScaledLogVariance == rhs.offsetScaledLogVariance;
  }
  friend constexpr bool operator!=(const ClockQuality& lhs,
                                   const ClockQuality& rhs) {
    return !(lhs == rhs);
  }
};

/// The portion of an Announce message that participates in the BMCA.
///
/// `senderPortIdentity` mirrors the PTP header sourcePortIdentity.
/// `receiverPortIdentity` is filled in by the local clock with the identity
/// of the ingress port; it is only used by dataset comparison part 2.
struct AnnounceDataset {
  std::uint8_t grandmasterPriority1{128U};
  ClockQuality grandmasterClockQuality{};
  std::uint8_t grandmasterPriority2{128U};
  ClockIdentity grandmasterIdentity{};
  std::uint16_t stepsRemoved{0U};
  PortIdentity senderPortIdentity{};
  PortIdentity receiverPortIdentity{};

  friend bool operator==(const AnnounceDataset& lhs,
                         const AnnounceDataset& rhs) {
    return lhs.grandmasterPriority1 == rhs.grandmasterPriority1 &&
           lhs.grandmasterClockQuality == rhs.grandmasterClockQuality &&
           lhs.grandmasterPriority2 == rhs.grandmasterPriority2 &&
           lhs.grandmasterIdentity == rhs.grandmasterIdentity &&
           lhs.stepsRemoved == rhs.stepsRemoved &&
           lhs.senderPortIdentity == rhs.senderPortIdentity &&
           lhs.receiverPortIdentity == rhs.receiverPortIdentity;
  }
  friend bool operator!=(const AnnounceDataset& lhs,
                         const AnnounceDataset& rhs) {
    return !(lhs == rhs);
  }
};

/// All BMCA port states from IEEE 1588-2019 clause 9.2.5.
enum class PortState {
  INITIALIZING,
  LISTENING,
  PRE_MASTER,
  MASTER,
  PASSIVE,
  UNCALIBRATED,
  SLAVE,
  FAULTY
};

inline const char* to_string(PortState state) {
  switch (state) {
    case PortState::INITIALIZING:
      return "INITIALIZING";
    case PortState::LISTENING:
      return "LISTENING";
    case PortState::PRE_MASTER:
      return "PRE_MASTER";
    case PortState::MASTER:
      return "MASTER";
    case PortState::PASSIVE:
      return "PASSIVE";
    case PortState::UNCALIBRATED:
      return "UNCALIBRATED";
    case PortState::SLAVE:
      return "SLAVE";
    case PortState::FAULTY:
      return "FAULTY";
  }
  return "UNKNOWN";
}

/// Result of the IEEE 1588-2019 clause 9.3.4 dataset comparison algorithm.
enum class DatasetComparisonResult {
  A_BETTER_THAN_B,
  B_BETTER_THAN_A,
  A_BETTER_BY_TOPOLOGY,
  B_BETTER_BY_TOPOLOGY,
  ERROR
};

inline const char* to_string(DatasetComparisonResult result) {
  switch (result) {
    case DatasetComparisonResult::A_BETTER_THAN_B:
      return "A_BETTER_THAN_B";
    case DatasetComparisonResult::B_BETTER_THAN_A:
      return "B_BETTER_THAN_A";
    case DatasetComparisonResult::A_BETTER_BY_TOPOLOGY:
      return "A_BETTER_BY_TOPOLOGY";
    case DatasetComparisonResult::B_BETTER_BY_TOPOLOGY:
      return "B_BETTER_BY_TOPOLOGY";
    case DatasetComparisonResult::ERROR:
      return "ERROR";
  }
  return "UNKNOWN";
}

inline constexpr bool a_is_better(DatasetComparisonResult result) {
  return result == DatasetComparisonResult::A_BETTER_THAN_B ||
         result == DatasetComparisonResult::A_BETTER_BY_TOPOLOGY;
}

inline constexpr bool b_is_better(DatasetComparisonResult result) {
  return result == DatasetComparisonResult::B_BETTER_THAN_A ||
         result == DatasetComparisonResult::B_BETTER_BY_TOPOLOGY;
}

inline constexpr bool is_topology_result(DatasetComparisonResult result) {
  return result == DatasetComparisonResult::A_BETTER_BY_TOPOLOGY ||
         result == DatasetComparisonResult::B_BETTER_BY_TOPOLOGY;
}

}  // namespace ptp

#endif  // PTP_TYPES_HPP
