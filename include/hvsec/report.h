#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace hvsec {

enum class Severity {
  kWarning,
  kError,
};

enum class Code {
  kOk = 0,
  // MPAM isolation violations.
  kMpamEl0VpmenDisabled,
  kMpamEl1VpmenDisabled,
  kMpamIdrTrapMissing,
  kMpamHcrUnsupported,
  kMpamPhyPartidOutOfRange,
  kMpamPhyPartidReserved,
  kMpamCrossTenantSharing,
  kMpamGuestPartidUnmapped,
  kMpamPmgOutOfRange,
  // SPE isolation violations.
  kSpeTrapMissing,
  kSpeE2pbNotEl2WhenDenied,
  kSpeE2pbHostOwned,
  kSpeE2pbReserved,
  kSpeBufferPtrOutOfBounds,
  kSpeBufferLimitMisaligned,
  kSpeBufferOutsideAuthorizedRange,
  kSpePhysicalAddressLeak,
  kSpeBufferEnabledOnSwitchOut,
  kSpePsbCsyncMissing,
};

struct Finding {
  Code code;
  Severity severity;
  std::uint32_t vm_id;
  std::string message;
};

class Report {
 public:
  void add(Code code, Severity severity, std::uint32_t vm_id,
           std::string message) {
    findings_.push_back(Finding{code, severity, vm_id, std::move(message)});
    if (severity == Severity::kError) {
      has_error_ = true;
    }
  }

  bool ok() const { return !has_error_; }

  const std::vector<Finding>& findings() const { return findings_; }

 private:
  std::vector<Finding> findings_;
  bool has_error_ = false;
};

}  // namespace hvsec
