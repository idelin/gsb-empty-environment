#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "cxl/hdm/hdm_bits.h"

namespace cxl {
namespace hdm {

// Mandatory alignment for HDM decoder Base/Size and CFMWS windows.
constexpr std::uint64_t HPA_ALIGNMENT_256MB = 1ULL << 28;

// Smallest legal interleave granularity (IG code 0).
constexpr std::uint64_t MIN_INTERLEAVE_GRANULARITY = 256ULL;

// PCI-SIG DVSEC ID assigned to the CXL HDM Decoder Capability structure.
constexpr std::uint16_t HDM_DECODER_DVSEC_ID = 0x0005;

enum class HdmCode : std::uint16_t {
    Ok = 0,
    TruncatedImage,
    UnsupportedCapability,
    UnsupportedRevision,
    EmptyDecoderSet,
    SizeIsZero,
    BaseNot256MbAligned,
    SizeNot256MbAligned,
    AddressRangeWraps64Bit,
    ReservedControlBitsSet,
    InvalidInterleaveWays,
    InvalidInterleaveGranularity,
    InvalidTargetType,
    CommitStateConflict,
    TargetCountMismatch,
    GranularityLargerThanRange,
    HpaRangeOverlap,
    OutsideCfmwsWindow,
    CfmwsWindowOverlap,
    CfmwsWindowInvalid,
    MissingParentWindow,
    InvalidTargetPort,
    EndpointMustBeOneWay,
    DpaGapInCommitOrder,
    DpaRangeOverlap,
    DpaExceedsDeviceCapacity,
    LockedDecoder,
    HpaNotMapped,
    UnknownTargetPort,
    InvalidArgument
};

const char* toString(HdmCode code) noexcept;

struct HdmError {
    HdmCode code = HdmCode::Ok;
    std::size_t node_index = static_cast<std::size_t>(-1);
    int decoder_index = -1;
    std::string detail;

    HdmError() = default;
    HdmError(HdmCode c, std::string msg = {})
        : code(c), detail(std::move(msg)) {}
    HdmError(HdmCode c, std::size_t node, int decoder, std::string msg = {})
        : code(c), node_index(node), decoder_index(decoder),
          detail(std::move(msg)) {}
};

class ValidationReport {
public:
    void add(HdmError e) { errors_.push_back(std::move(e)); }
    void add(HdmCode code, const std::string& detail = {}) {
        errors_.emplace_back(code, detail);
    }
    void add(HdmCode code, std::size_t node, int decoder,
             const std::string& detail = {}) {
        errors_.emplace_back(code, node, decoder, detail);
    }

    bool ok() const noexcept { return errors_.empty(); }
    explicit operator bool() const noexcept { return ok(); }
    const std::vector<HdmError>& errors() const noexcept { return errors_; }

    bool contains(HdmCode code) const noexcept {
        for (const HdmError& e : errors_) {
            if (e.code == code) {
                return true;
            }
        }
        return false;
    }

    std::string describe() const;

private:
    std::vector<HdmError> errors_;
};

template <typename T>
class HdmResult {
public:
    HdmResult(T value) : value_(std::move(value)) {}  // NOLINT implicit
    HdmResult(HdmError error) : error_(std::move(error)), has_error_(true) {}

    bool ok() const noexcept { return !has_error_; }
    explicit operator bool() const noexcept { return ok(); }

    const T& value() const { return value_; }
    T& value() { return value_; }
    const HdmError& error() const { return error_; }

private:
    T value_{};
    HdmError error_{};
    bool has_error_ = false;
};

template <>
class HdmResult<void> {
public:
    HdmResult() = default;
    HdmResult(HdmError error) : error_(std::move(error)), has_error_(true) {}

    bool ok() const noexcept { return !has_error_; }
    explicit operator bool() const noexcept { return ok(); }
    const HdmError& error() const { return error_; }

private:
    HdmError error_{};
    bool has_error_ = false;
};

}  // namespace hdm
}  // namespace cxl
