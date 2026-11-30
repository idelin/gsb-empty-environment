#include "bgpsec/bgpsec.hpp"

#include <cstring>
#include <limits>
#include <unordered_set>

namespace bgpsec {
namespace {

constexpr std::uint8_t kAttributeOptional = 0x80;
constexpr std::uint8_t kAttributeTransitive = 0x40;
constexpr std::uint8_t kAttributeExtendedLength = 0x10;
constexpr std::uint8_t kAttributeReservedFlags = 0x20 | 0x40;

constexpr std::uint16_t kAfiIpv4 = 1;
constexpr std::uint16_t kAfiIpv6 = 2;
constexpr std::uint8_t kSafiUnicast = 1;

constexpr std::uint32_t kPrivateAs16Begin = 64512;
constexpr std::uint32_t kPrivateAs16End = 65534;

constexpr std::size_t kMaxBgpFrame = 4096;
constexpr std::size_t kSignatureBlockFixedFields = 24;

bool checked_add(std::size_t a, std::size_t b, std::size_t& result) noexcept {
  if (a > std::numeric_limits<std::size_t>::max() - b) {
    return false;
  }
  result = a + b;
  return true;
}

bool checked_mul(std::size_t count, std::size_t unit,
                 std::size_t& result) noexcept {
  if (count != 0 && unit > std::numeric_limits<std::size_t>::max() / count) {
    return false;
  }
  result = count * unit;
  return true;
}

std::uint16_t read_be16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(
      static_cast<std::uint16_t>(p[0]) << 8 |
      static_cast<std::uint16_t>(p[1]));
}

std::uint32_t read_be32(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) << 24 |
         static_cast<std::uint32_t>(p[1]) << 16 |
         static_cast<std::uint32_t>(p[2]) << 8 |
         static_cast<std::uint32_t>(p[3]);
}

void write_be16(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>(value >> 8));
  out.push_back(static_cast<std::uint8_t>(value & 0xff));
}

void write_be32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>(value >> 24));
  out.push_back(static_cast<std::uint8_t>(value >> 16));
  out.push_back(static_cast<std::uint8_t>(value >> 8));
  out.push_back(static_cast<std::uint8_t>(value & 0xff));
}

void append_bytes(std::vector<std::uint8_t>& out, const std::uint8_t* data,
                  std::size_t length) {
  out.insert(out.end(), data, data + length);
}

class Reader {
 public:
  Reader(const std::uint8_t* data, std::size_t size)
      : data_(data), size_(size) {}

  std::size_t remaining() const noexcept { return size_ - position_; }
  std::size_t position() const noexcept { return position_; }

  bool require(std::size_t length) const noexcept {
    return length <= remaining();
  }

  std::optional<std::uint8_t> u8() noexcept {
    if (!require(1)) {
      return std::nullopt;
    }
    std::uint8_t value = data_[position_];
    ++position_;
    return value;
  }

  std::optional<std::uint16_t> u16() noexcept {
    if (!require(2)) {
      return std::nullopt;
    }
    std::uint16_t value = read_be16(data_ + position_);
    position_ += 2;
    return value;
  }

  std::optional<std::uint32_t> u32() noexcept {
    if (!require(4)) {
      return std::nullopt;
    }
    std::uint32_t value = read_be32(data_ + position_);
    position_ += 4;
    return value;
  }

  bool bytes(std::size_t length, Span<const std::uint8_t>& span) noexcept {
    if (!require(length)) {
      return false;
    }
    span = Span<const std::uint8_t>(data_ + position_, length);
    position_ += length;
    return true;
  }

  bool skip(std::size_t length) noexcept {
    if (!require(length)) {
      return false;
    }
    position_ += length;
    return true;
  }

 private:
  const std::uint8_t* data_;
  std::size_t size_;
  std::size_t position_ = 0;
};

std::size_t prefix_byte_length(std::uint8_t prefix_length) noexcept {
  return (static_cast<std::size_t>(prefix_length) + 7u) / 8u;
}

std::error_code check_prefix_bytes(
    std::uint16_t afi, std::uint8_t prefix_length,
    const std::vector<std::uint8_t>& address) {
  std::uint16_t max_length = (afi == kAfiIpv6) ? 128 : 32;
  if (prefix_length > max_length) {
    return make_error_code(Errc::InvalidPrefixLength);
  }
  std::size_t expected = prefix_byte_length(prefix_length);
  if (address.size() != expected) {
    return make_error_code(Errc::MalformedPrefix);
  }
  if (prefix_length % 8 != 0 && !address.empty()) {
    unsigned used_bits = static_cast<unsigned>(prefix_length) % 8u;
    std::uint8_t host_mask = static_cast<std::uint8_t>(0xffu >> used_bits);
    if ((address.back() & host_mask) != 0) {
      return make_error_code(Errc::MalformedPrefix);
    }
  }
  return {};
}

std::error_code read_single_nlri(Reader& reader, std::uint16_t afi,
                                 Prefix& prefix) {
  auto length = reader.u8();
  if (!length.has_value()) {
    return make_error_code(Errc::TruncatedMessage);
  }
  prefix.afi = afi;
  prefix.prefix_length = *length;
  std::size_t byte_count = prefix_byte_length(*length);
  Span<const std::uint8_t> raw;
  if (!reader.bytes(byte_count, raw)) {
    return make_error_code(Errc::TruncatedMessage);
  }
  prefix.address.assign(raw.begin(), raw.end());
  return check_prefix_bytes(afi, *length, prefix.address);
}

std::error_code check_bgpsec_attribute_flags(std::uint8_t flags) {
  if ((flags & kAttributeOptional) == 0) {
    return make_error_code(Errc::MalformedAttribute);
  }
  if ((flags & kAttributeTransitive) != 0) {
    return make_error_code(Errc::MalformedAttribute);
  }
  if ((flags & kAttributeReservedFlags) != 0) {
    return make_error_code(Errc::MalformedAttribute);
  }
  return {};
}

void append_nlri_triple(std::vector<std::uint8_t>& out, const Prefix& nlri,
                        std::uint16_t afi, std::uint8_t safi) {
  write_be16(out, afi);
  out.push_back(safi);
  out.push_back(nlri.prefix_length);
  append_bytes(out, nlri.address.data(), nlri.address.size());
}

}  // namespace

namespace {

class BgpsecErrorCategory : public std::error_category {
 public:
  const char* name() const noexcept override { return "bgpsec"; }

  std::string message(int condition) const override {
    switch (static_cast<Errc>(condition)) {
      case Errc::Ok:
        return "ok";
      case Errc::TruncatedMessage:
        return "truncated BGP message";
      case Errc::MalformedMessage:
        return "malformed BGP message";
      case Errc::TrailingBytes:
        return "trailing bytes after parsed structure";
      case Errc::MalformedAttribute:
        return "malformed path attribute";
      case Errc::TruncatedBgpsecPath:
        return "truncated BGPsec_PATH attribute";
      case Errc::ReservedFlagNonZero:
        return "reserved flag bits must be zero";
      case Errc::UnsupportedAlgorithmSuite:
        return "unsupported BGPsec algorithm suite";
      case Errc::SignatureBlockCountMismatch:
        return "Secure_Path and Signature_Block counts differ";
      case Errc::SequenceNumberMismatch:
        return "signature block sequence number mismatch";
      case Errc::EmptySecurePath:
        return "empty Secure_Path segment list";
      case Errc::PcountZeroOutsideConfed:
        return "non-confederation segment with pCount zero";
      case Errc::PcountOutOfSequence:
        return "Secure_Path pCount out of sequence";
      case Errc::AsLoopDetected:
        return "AS path loop detected";
      case Errc::PrivateAsnOnPublicPeer:
        return "private ASN crossing public peer";
      case Errc::InvalidAsNumber:
        return "invalid AS number";
      case Errc::AsPathAndBgpsecMixed:
        return "AS_PATH and BGPsec_PATH must not coexist";
      case Errc::DowngradeFromBgpsecPeer:
        return "BGPsec peer downgraded to unsigned AS_PATH";
      case Errc::UnsupportedAfi:
        return "unsupported address family";
      case Errc::UnsupportedSafi:
        return "unsupported subsequent address family";
      case Errc::InvalidPrefixLength:
        return "invalid prefix length";
      case Errc::MalformedPrefix:
        return "malformed prefix";
      case Errc::MissingBgpsecNlri:
        return "BGPsec UPDATE lacks an NLRI";
      case Errc::SignatureVerificationFailed:
        return "signature verification failed";
      case Errc::TbsIndexOutOfRange:
        return "TBS hop index out of range";
    }
    return "unknown BGPsec error";
  }
};

}  // namespace

const std::error_category& bgpsec_category() noexcept {
  static const BgpsecErrorCategory category;
  return category;
}

std::error_code parse_mp_reach(Span<const std::uint8_t> value,
                               MpReachNlri& out) {
  Reader reader(value.data(), value.size());
  auto afi = reader.u16();
  auto safi = reader.u8();
  auto nh_length = reader.u8();
  if (!afi.has_value() || !safi.has_value() || !nh_length.has_value()) {
    return make_error_code(Errc::TruncatedMessage);
  }
  if (*afi != kAfiIpv4 && *afi != kAfiIpv6) {
    return make_error_code(Errc::UnsupportedAfi);
  }
  if (*safi != kSafiUnicast) {
    return make_error_code(Errc::UnsupportedSafi);
  }
  if (*nh_length == 0) {
    return make_error_code(Errc::MalformedAttribute);
  }
  Span<const std::uint8_t> next_hop;
  if (!reader.bytes(*nh_length, next_hop)) {
    return make_error_code(Errc::TruncatedMessage);
  }
  out.afi = *afi;
  out.safi = *safi;
  out.next_hop.assign(next_hop.begin(), next_hop.end());
  auto reserved = reader.u8();
  if (!reserved.has_value()) {
    return make_error_code(Errc::TruncatedMessage);
  }
  if (*reserved != 0) {
    return make_error_code(Errc::MalformedAttribute);
  }
  if (reader.remaining() == 0) {
    return make_error_code(Errc::MissingBgpsecNlri);
  }
  std::error_code error = read_single_nlri(reader, *afi, out.nlri);
  if (error) {
    return error;
  }
  if (reader.remaining() != 0) {
    return make_error_code(Errc::MalformedAttribute);
  }
  return {};
}

std::error_code parse_bgpsec_path(Span<const std::uint8_t> value,
                                  BgpsecPath& out) {
  Reader reader(value.data(), value.size());

  auto sp_length = reader.u16();
  if (!sp_length.has_value()) {
    return make_error_code(Errc::TruncatedBgpsecPath);
  }
  if (*sp_length % kSecureSegmentLength != 0) {
    return make_error_code(Errc::MalformedAttribute);
  }
  std::size_t segment_count =
      static_cast<std::size_t>(*sp_length) / kSecureSegmentLength;
  std::size_t sp_start = reader.position();
  if (!reader.skip(*sp_length)) {
    return make_error_code(Errc::TruncatedBgpsecPath);
  }

  if (segment_count == 0) {
    if (reader.remaining() != 0) {
      return make_error_code(Errc::TrailingBytes);
    }
    return make_error_code(Errc::EmptySecurePath);
  }

  Reader sp_reader(value.data() + sp_start, *sp_length);
  for (std::size_t index = 0; index < segment_count; ++index) {
    auto pcount = sp_reader.u8();
    auto flags = sp_reader.u8();
    auto as_number = sp_reader.u32();
    if (!pcount.has_value() || !flags.has_value() || !as_number.has_value()) {
      return make_error_code(Errc::TruncatedBgpsecPath);
    }
    if ((*flags & ~kConfedSegmentFlag) != 0) {
      return make_error_code(Errc::ReservedFlagNonZero);
    }
    if (*as_number == 0) {
      return make_error_code(Errc::InvalidAsNumber);
    }
    out.secure_segments.push_back({*pcount, *flags, *as_number});
  }

  while (true) {
    if (reader.remaining() == 0) {
      break;
    }
    std::size_t block_start = reader.position();
    auto block_length = reader.u16();
    if (!block_length.has_value()) {
      return make_error_code(Errc::TruncatedBgpsecPath);
    }
    if (*block_length < kSignatureBlockFixedFields) {
      return make_error_code(Errc::MalformedAttribute);
    }
    std::size_t block_end = 0;
    if (!checked_add(block_start,
                     static_cast<std::size_t>(*block_length), block_end)) {
      return make_error_code(Errc::TruncatedBgpsecPath);
    }
    if (block_end > value.size()) {
      return make_error_code(Errc::TruncatedBgpsecPath);
    }

    std::size_t block_content =
        static_cast<std::size_t>(*block_length) - 2;
    Reader block_reader(value.data() + block_start + 2, block_content);
    auto suite = block_reader.u8();
    auto sequence = block_reader.u8();
    Span<const std::uint8_t> ski;
    if (!suite.has_value() || !sequence.has_value() ||
        !block_reader.bytes(kSkiLength, ski)) {
      return make_error_code(Errc::TruncatedBgpsecPath);
    }
    auto sig_length = block_reader.u16();
    if (!sig_length.has_value()) {
      return make_error_code(Errc::TruncatedBgpsecPath);
    }
    std::size_t consumed_with_signature = 0;
    if (!checked_add(block_reader.position(),
                     static_cast<std::size_t>(*sig_length),
                     consumed_with_signature)) {
      return make_error_code(Errc::TruncatedBgpsecPath);
    }
    if (consumed_with_signature != block_content) {
      return make_error_code(Errc::MalformedAttribute);
    }
    Span<const std::uint8_t> signature;
    if (!block_reader.bytes(*sig_length, signature)) {
      return make_error_code(Errc::TruncatedBgpsecPath);
    }
    if (block_reader.remaining() != 0) {
      return make_error_code(Errc::TrailingBytes);
    }
    reader.skip(block_content);

    SignatureBlock block;
    block.algorithm_suite = *suite;
    if (block.algorithm_suite != kAlgSuiteEcdsaP256Sha256) {
      return make_error_code(Errc::UnsupportedAlgorithmSuite);
    }
    block.sequence_number = *sequence;
    std::memcpy(block.ski.data(), ski.data(), kSkiLength);
    block.signature.assign(signature.begin(), signature.end());
    out.signature_blocks.push_back(std::move(block));
  }

  if (reader.remaining() != 0) {
    return make_error_code(Errc::TrailingBytes);
  }
  if (out.signature_blocks.size() != out.secure_segments.size()) {
    return make_error_code(Errc::SignatureBlockCountMismatch);
  }
  for (std::size_t index = 0; index < out.signature_blocks.size(); ++index) {
    if (out.signature_blocks[index].sequence_number !=
        out.secure_segments[index].pcount) {
      return make_error_code(Errc::SequenceNumberMismatch);
    }
  }
  return {};
}

std::error_code parse_update(Span<const std::uint8_t> frame,
                             ParsedUpdate& out) {
  constexpr std::size_t kBgpHeaderLength = 19;
  constexpr std::size_t kMarkerLength = 16;
  constexpr std::uint8_t kUpdateType = 2;

  Reader reader(frame.data(), frame.size());
  Span<const std::uint8_t> marker;
  if (!reader.bytes(kMarkerLength, marker)) {
    return make_error_code(Errc::TruncatedMessage);
  }
  for (std::uint8_t octet : marker) {
    if (octet != 0xff) {
      return make_error_code(Errc::MalformedMessage);
    }
  }
  auto total_length = reader.u16();
  auto message_type = reader.u8();
  if (!total_length.has_value() || !message_type.has_value()) {
    return make_error_code(Errc::TruncatedMessage);
  }
  if (*total_length < kBgpHeaderLength || *total_length > kMaxBgpFrame) {
    return make_error_code(Errc::MalformedMessage);
  }
  if (frame.size() != static_cast<std::size_t>(*total_length)) {
    return make_error_code(Errc::MalformedMessage);
  }
  if (*message_type != kUpdateType) {
    return make_error_code(Errc::MalformedMessage);
  }

  auto withdrawn_length = reader.u16();
  auto path_attr_length = reader.u16();
  if (!withdrawn_length.has_value() || !path_attr_length.has_value()) {
    return make_error_code(Errc::TruncatedMessage);
  }
  if (!reader.skip(*withdrawn_length)) {
    return make_error_code(Errc::TruncatedMessage);
  }

  std::size_t pa_end = 0;
  if (!checked_add(reader.position(),
                   static_cast<std::size_t>(*path_attr_length), pa_end) ||
      pa_end > frame.size()) {
    return make_error_code(Errc::TruncatedMessage);
  }

  while (reader.position() < pa_end) {
    auto flags = reader.u8();
    auto type = reader.u8();
    if (!flags.has_value() || !type.has_value()) {
      return make_error_code(Errc::TruncatedMessage);
    }
    std::size_t attr_length = 0;
    if ((*flags & kAttributeExtendedLength) != 0) {
      auto long_length = reader.u16();
      if (!long_length.has_value()) {
        return make_error_code(Errc::TruncatedMessage);
      }
      attr_length = *long_length;
    } else {
      auto short_length = reader.u8();
      if (!short_length.has_value()) {
        return make_error_code(Errc::TruncatedMessage);
      }
      attr_length = *short_length;
    }
    std::size_t attr_end = 0;
    if (!checked_add(reader.position(), attr_length, attr_end) ||
        attr_end > pa_end) {
      return make_error_code(Errc::TruncatedMessage);
    }
    Span<const std::uint8_t> value;
    if (!reader.bytes(attr_length, value)) {
      return make_error_code(Errc::TruncatedMessage);
    }

    switch (*type) {
      case kPathAttributeAsPath:
        out.has_as_path = true;
        break;
      case kPathAttributeMpReach: {
        if (out.mp_reach.has_value()) {
          return make_error_code(Errc::MalformedAttribute);
        }
        MpReachNlri mp_reach;
        std::error_code error = parse_mp_reach(value, mp_reach);
        if (error) {
          return error;
        }
        out.mp_reach = std::move(mp_reach);
        break;
      }
      case kPathAttributeBgpsec: {
        if (out.bgpsec_path.has_value()) {
          return make_error_code(Errc::MalformedAttribute);
        }
        std::error_code flag_error =
            check_bgpsec_attribute_flags(*flags);
        if (flag_error) {
          return flag_error;
        }
        BgpsecPath path;
        std::error_code error = parse_bgpsec_path(value, path);
        if (error) {
          return error;
        }
        out.bgpsec_path = std::move(path);
        break;
      }
      default:
        break;
    }
  }
  if (reader.position() != pa_end) {
    return make_error_code(Errc::TrailingBytes);
  }

  std::size_t nlri_count = 0;
  while (reader.remaining() != 0) {
    Prefix prefix;
    std::error_code error = read_single_nlri(reader, kAfiIpv4, prefix);
    if (error) {
      return error;
    }
    if (nlri_count == 0) {
      out.legacy_nlri = std::move(prefix);
    }
    ++nlri_count;
  }
  if (out.bgpsec_path.has_value()) {
    if (!out.mp_reach.has_value() && nlri_count != 1) {
      return make_error_code(Errc::MissingBgpsecNlri);
    }
    if (out.mp_reach.has_value() && nlri_count != 0) {
      return make_error_code(Errc::MalformedAttribute);
    }
  }
  return {};
}

std::error_code validate_secure_path(const BgpsecPath& path,
                                     const PeerPolicy& policy) {
  if (path.secure_segments.empty()) {
    return make_error_code(Errc::EmptySecurePath);
  }
  std::uint32_t non_confed_count = 0;
  std::unordered_set<std::uint32_t> observed;
  for (const SecurePathSegment& segment : path.secure_segments) {
    if (!segment.is_confederation()) {
      if (segment.pcount == 0 && non_confed_count != 0) {
        return make_error_code(Errc::PcountZeroOutsideConfed);
      }
      if (segment.pcount != static_cast<std::uint8_t>(non_confed_count)) {
        return make_error_code(Errc::PcountOutOfSequence);
      }
      ++non_confed_count;
      if (!observed.insert(segment.as_number).second) {
        return make_error_code(Errc::AsLoopDetected);
      }
      if (policy.public_peer &&
          segment.as_number >= kPrivateAs16Begin &&
          segment.as_number <= kPrivateAs16End) {
        return make_error_code(Errc::PrivateAsnOnPublicPeer);
      }
    }
  }
  return {};
}

std::error_code build_tbs(const BgpsecPath& path, std::uint32_t target_as,
                          const Prefix& nlri, std::uint16_t afi,
                          std::uint8_t safi, std::size_t hop,
                          std::vector<std::uint8_t>& out) {
  out.clear();
  if (hop >= path.secure_segments.size()) {
    return make_error_code(Errc::TbsIndexOutOfRange);
  }

  write_be32(out, target_as);
  write_be32(out, path.secure_segments[hop].as_number);

  std::size_t signature_segment_length = 0;
  for (std::size_t block = 0; block < hop; ++block) {
    const SignatureBlock& current = path.signature_blocks[block];
    std::size_t block_bytes = 0;
    if (!checked_add(
            kSkiLength + 4,
            current.signature.size(), block_bytes) ||
        !checked_add(signature_segment_length, block_bytes,
                     signature_segment_length)) {
      return make_error_code(Errc::MalformedAttribute);
    }
  }
  write_be16(out, static_cast<std::uint16_t>(signature_segment_length));

  for (std::size_t block = 0; block < hop; ++block) {
    const SignatureBlock& current = path.signature_blocks[block];
    out.push_back(current.algorithm_suite);
    out.push_back(current.sequence_number);
    append_bytes(out, current.ski.data(), current.ski.size());
    write_be16(out, static_cast<std::uint16_t>(current.signature.size()));
    append_bytes(out, current.signature.data(), current.signature.size());
  }

  std::size_t secure_path_length = 0;
  if (!checked_mul(hop + 1, kSecureSegmentLength, secure_path_length)) {
    return make_error_code(Errc::MalformedAttribute);
  }
  write_be16(out, static_cast<std::uint16_t>(secure_path_length));
  for (std::size_t segment = 0; segment <= hop; ++segment) {
    const SecurePathSegment& current = path.secure_segments[segment];
    out.push_back(static_cast<std::uint8_t>(current.pcount));
    out.push_back(current.flags);
    write_be32(out, current.as_number);
  }

  out.push_back(kAlgSuiteEcdsaP256Sha256);
  append_nlri_triple(out, nlri, afi, safi);
  return {};
}

std::error_code validate_update(const ParsedUpdate& update,
                                const PeerPolicy& policy,
                                const VerifyCallback& callback,
                                std::vector<HopVerification>* hops) {
  if (!update.bgpsec_path.has_value()) {
    if (policy.expect_bgpsec) {
      return make_error_code(Errc::DowngradeFromBgpsecPeer);
    }
    return {};
  }

  if (update.has_as_path) {
    return make_error_code(Errc::AsPathAndBgpsecMixed);
  }

  std::uint16_t afi = 0;
  std::uint8_t safi = 0;
  const Prefix* nlri = nullptr;
  if (update.mp_reach.has_value()) {
    afi = update.mp_reach->afi;
    safi = update.mp_reach->safi;
    nlri = &update.mp_reach->nlri;
  } else if (update.legacy_nlri.has_value()) {
    afi = kAfiIpv4;
    safi = kSafiUnicast;
    nlri = &*update.legacy_nlri;
  } else {
    return make_error_code(Errc::MissingBgpsecNlri);
  }

  const BgpsecPath& path = *update.bgpsec_path;
  std::error_code path_error = validate_secure_path(path, policy);
  if (path_error) {
    return path_error;
  }

  std::vector<std::vector<std::uint8_t>> tbs_buffers(path.secure_segments.size());
  for (std::size_t reverse = 0; reverse < path.secure_segments.size();
       ++reverse) {
    std::size_t hop = path.secure_segments.size() - 1 - reverse;
    std::uint32_t target_as =
        (hop + 1 < path.secure_segments.size())
            ? path.secure_segments[hop + 1].as_number
            : policy.local_as;
    std::error_code tbs_error =
        build_tbs(path, target_as, *nlri, afi, safi, hop, tbs_buffers[hop]);
    if (tbs_error) {
      return tbs_error;
    }

    HopVerification verification;
    verification.signing_as = path.secure_segments[hop].as_number;
    verification.confederation_segment =
        path.secure_segments[hop].is_confederation();
    verification.hop = hop;
    verification.afi = afi;
    verification.safi = safi;
    verification.ski = path.signature_blocks[hop].ski.data();
    verification.ski_length = kSkiLength;
    verification.signature =
        path.signature_blocks[hop].signature.data();
    verification.signature_length =
        path.signature_blocks[hop].signature.size();
    verification.to_be_signed = &tbs_buffers[hop];

    std::string detail;
    if (!callback(verification, &detail)) {
      return make_error_code(Errc::SignatureVerificationFailed);
    }
    if (hops != nullptr) {
      hops->push_back(verification);
    }
  }
  return {};
}

}  // namespace bgpsec
