#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace bgpsec {

template <typename T>
class Span {
 public:
  Span() noexcept = default;
  Span(const T* data, std::size_t size) noexcept : data_(data), size_(size) {}
  template <typename C>
  Span(const C& container) noexcept
      : data_(container.data()), size_(container.size()) {}

  const T* data() const noexcept { return data_; }
  std::size_t size() const noexcept { return size_; }
  bool empty() const noexcept { return size_ == 0; }
  const T* begin() const noexcept { return data_; }
  const T* end() const noexcept { return data_ + size_; }
  const T& operator[](std::size_t index) const noexcept {
    return data_[index];
  }

 private:
  const T* data_ = nullptr;
  std::size_t size_ = 0;
};

inline constexpr std::uint8_t kPathAttributeBgpsec = 33;
inline constexpr std::uint8_t kPathAttributeAsPath = 2;
inline constexpr std::uint8_t kPathAttributeMpReach = 14;

inline constexpr std::uint8_t kAlgSuiteEcdsaP256Sha256 = 1;
inline constexpr std::uint8_t kConfedSegmentFlag = 0x80;
inline constexpr std::size_t kSkiLength = 20;
inline constexpr std::size_t kSecureSegmentLength = 6;

enum class Errc {
  Ok = 0,
  TruncatedMessage,
  MalformedMessage,
  TrailingBytes,
  MalformedAttribute,
  TruncatedBgpsecPath,
  ReservedFlagNonZero,
  UnsupportedAlgorithmSuite,
  SignatureBlockCountMismatch,
  SequenceNumberMismatch,
  EmptySecurePath,
  PcountZeroOutsideConfed,
  PcountOutOfSequence,
  AsLoopDetected,
  PrivateAsnOnPublicPeer,
  InvalidAsNumber,
  AsPathAndBgpsecMixed,
  DowngradeFromBgpsecPeer,
  UnsupportedAfi,
  UnsupportedSafi,
  InvalidPrefixLength,
  MalformedPrefix,
  MissingBgpsecNlri,
  SignatureVerificationFailed,
  TbsIndexOutOfRange
};

const std::error_category& bgpsec_category() noexcept;

struct SecurePathSegment {
  std::uint32_t pcount = 0;
  std::uint8_t flags = 0;
  std::uint32_t as_number = 0;

  bool is_confederation() const noexcept {
    return (flags & kConfedSegmentFlag) != 0;
  }
};

struct SignatureBlock {
  std::uint8_t algorithm_suite = 0;
  std::uint8_t sequence_number = 0;
  std::array<std::uint8_t, kSkiLength> ski{};
  std::vector<std::uint8_t> signature;
};

struct BgpsecPath {
  std::vector<SecurePathSegment> secure_segments;
  std::vector<SignatureBlock> signature_blocks;
};

struct Prefix {
  std::uint16_t afi = 0;
  std::uint8_t prefix_length = 0;
  std::vector<std::uint8_t> address;
};

struct MpReachNlri {
  std::uint16_t afi = 0;
  std::uint8_t safi = 0;
  std::vector<std::uint8_t> next_hop;
  Prefix nlri;
};

struct ParsedUpdate {
  std::optional<BgpsecPath> bgpsec_path;
  bool has_as_path = false;
  std::optional<MpReachNlri> mp_reach;
  std::optional<Prefix> legacy_nlri;
};

struct PeerPolicy {
  std::uint32_t local_as = 0;
  bool expect_bgpsec = false;
  bool public_peer = true;
};

struct HopVerification {
  std::uint32_t signing_as = 0;
  bool confederation_segment = false;
  std::size_t hop = 0;
  std::uint16_t afi = 0;
  std::uint8_t safi = 0;
  const std::uint8_t* ski = nullptr;
  std::size_t ski_length = 0;
  const std::uint8_t* signature = nullptr;
  std::size_t signature_length = 0;
  const std::vector<std::uint8_t>* to_be_signed = nullptr;
};

using VerifyCallback =
    std::function<bool(const HopVerification&, std::string* error_detail)>;

std::error_code parse_update(Span<const std::uint8_t> frame,
                             ParsedUpdate& out);

std::error_code parse_bgpsec_path(Span<const std::uint8_t> attribute_value,
                                  BgpsecPath& out);

std::error_code parse_mp_reach(Span<const std::uint8_t> attribute_value,
                               MpReachNlri& out);

std::error_code validate_secure_path(const BgpsecPath& path,
                                     const PeerPolicy& policy);

std::error_code build_tbs(const BgpsecPath& path,
                          std::uint32_t target_as,
                          const Prefix& nlri,
                          std::uint16_t afi,
                          std::uint8_t safi,
                          std::size_t hop,
                          std::vector<std::uint8_t>& out);

std::error_code validate_update(const ParsedUpdate& update,
                                const PeerPolicy& policy,
                                const VerifyCallback& callback,
                                std::vector<HopVerification>* hops = nullptr);

}  // namespace bgpsec

namespace std {
template <>
struct is_error_code_enum<bgpsec::Errc> : true_type {};
}  // namespace std

namespace bgpsec {

inline std::error_code make_error_code(Errc e) noexcept {
  return {static_cast<int>(e), bgpsec_category()};
}

}  // namespace bgpsec
