#ifndef ECH_VERIFY_INTERNAL_H
#define ECH_VERIFY_INTERNAL_H

#include "ech_verify/ech_verify.h"

#include <cstring>

namespace ech_verify {
namespace detail {

// Bounds-checked big-endian cursor over a fixed byte buffer.
class Reader {
 public:
  explicit Reader(ByteView buf) : buf_(buf.data), end_(buf.data + buf.size) {}
  Reader(const std::uint8_t* data, std::size_t size) : buf_(data), end_(data + size) {}

  bool empty() const noexcept { return buf_ == end_; }
  std::size_t remaining() const noexcept {
    return static_cast<std::size_t>(end_ - buf_);
  }
  const std::uint8_t* pos() const noexcept { return buf_; }

  bool readU8(std::uint8_t* out) noexcept {
    if (remaining() < 1) return false;
    *out = *buf_;
    ++buf_;
    return true;
  }

  bool readU16(std::uint16_t* out) noexcept {
    if (remaining() < 2) return false;
    std::uint16_t v = static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(buf_[0]) << 8 |
        static_cast<std::uint16_t>(buf_[1]));
    *out = v;
    buf_ += 2;
    return true;
  }

  bool readBytes(std::size_t n, ByteView* out) noexcept {
    if (remaining() < n) return false;
    *out = ByteView(buf_, n);
    buf_ += n;
    return true;
  }

  // Length-prefixed (uint16) opaque vector.
  bool readU16LengthPrefixed(ByteView* out) noexcept {
    std::uint16_t len = 0;
    if (!readU16(&len)) return false;
    return readBytes(static_cast<std::size_t>(len), out);
  }

  // Length-prefixed (uint8) opaque vector.
  bool readU8LengthPrefixed(ByteView* out) noexcept {
    std::uint8_t len = 0;
    if (!readU8(&len)) return false;
    return readBytes(static_cast<std::size_t>(len), out);
  }

  bool skip(std::size_t n) noexcept {
    if (remaining() < n) return false;
    buf_ += n;
    return true;
  }

 private:
  const std::uint8_t* buf_;
  const std::uint8_t* end_;
};

inline void appendU8(std::vector<std::uint8_t>* out, std::uint8_t v) {
  out->push_back(v);
}

inline void appendU16(std::vector<std::uint8_t>* out, std::uint16_t v) {
  out->push_back(static_cast<std::uint8_t>((v >> 8) & 0xff));
  out->push_back(static_cast<std::uint8_t>(v & 0xff));
}

inline void appendBytes(std::vector<std::uint8_t>* out, ByteView v) {
  out->insert(out->end(), v.data, v.data + v.size);
}

inline void appendU16Prefixed(std::vector<std::uint8_t>* out, ByteView v) {
  appendU16(out, static_cast<std::uint16_t>(v.size));
  appendBytes(out, v);
}

inline void appendU8Prefixed(std::vector<std::uint8_t>* out, ByteView v) {
  appendU8(out, static_cast<std::uint8_t>(v.size));
  appendBytes(out, v);
}

bool caseInsensitiveAsciiEqual(ByteView a, ByteView b) noexcept;
bool isValidDnsName(ByteView name) noexcept;

const Extension* findExtension(const std::vector<Extension>& exts,
                               std::uint16_t type) noexcept;

// Returns kOk or kDuplicateExtension if a type appears more than once.
EchStatus checkNoDuplicateExtensions(const std::vector<Extension>& exts) noexcept;

// Parsed outer encrypted_client_hello extension (message type outer).
struct OuterEch {
  std::uint8_t message_type = 0;
  std::uint8_t config_id = 0;
  std::uint16_t kem_id = 0;
  std::vector<HpkeCipherSuite> suites;
  ByteView enc;
  ByteView payload;
};

EchStatus parseOuterEch(const Extension& ext, OuterEch* out);
bool extractHostName(const Extension& sni_ext, ByteView* host);
EchStatus checkInnerSupportedVersions(const ParsedClientHello& inner);
EchStatus checkInnerEchExtension(const ParsedClientHello& inner);
EchStatus reconstructInnerExtensions(const ParsedClientHello& outer,
                                     const ParsedClientHello& inner,
                                     std::vector<Extension>* rebuilt);

EchStatus parseClientHelloImpl(ByteView body, bool allow_trailing,
                               ParsedClientHello* out,
                               std::size_t* consumed);

}  // namespace detail
}  // namespace ech_verify

#endif  // ECH_VERIFY_INTERNAL_H
