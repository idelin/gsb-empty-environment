#include "ech_verify_internal.h"

#include <algorithm>
#include <cstring>

namespace ech_verify {

using detail::Reader;
using detail::appendBytes;
using detail::appendU16;
using detail::appendU16Prefixed;
using detail::appendU8;
using detail::appendU8Prefixed;

namespace {

constexpr std::uint8_t kHandshakeClientHello = 1;
}  // namespace

namespace detail {

EchStatus parseExtensions(Reader* r, std::vector<Extension>* out) {
  ByteView ext_blob;
  if (!r->readU16LengthPrefixed(&ext_blob)) {
    return EchStatus::kBadExtensions;
  }
  Reader er(ext_blob);
  while (!er.empty()) {
    Extension e;
    if (!er.readU16(&e.type)) return EchStatus::kBadExtensions;
    if (!er.readU16LengthPrefixed(&e.data)) {
      return EchStatus::kBadExtensions;
    }
    out->push_back(e);
  }
  return EchStatus::kOk;
}

EchStatus parseClientHelloImpl(ByteView body, bool allow_trailing,
                               ParsedClientHello* out,
                               std::size_t* consumed) {
  *out = ParsedClientHello{};
  out->raw = body;
  Reader r(body);

  if (!r.readU16(&out->legacy_version)) return EchStatus::kTruncated;
  ByteView random;
  if (!r.readBytes(32, &random)) return EchStatus::kBadRandomLength;
  out->random = random;

  if (!r.readU8LengthPrefixed(&out->legacy_session_id)) {
    return EchStatus::kBadSessionId;
  }
  if (out->legacy_session_id.size > 32) return EchStatus::kBadSessionId;

  if (!r.readU16LengthPrefixed(&out->cipher_suites)) {
    return EchStatus::kBadCipherSuites;
  }
  if (out->cipher_suites.size < 2 ||
      (out->cipher_suites.size % 2) != 0) {
    return EchStatus::kBadCipherSuites;
  }

  if (!r.readU8LengthPrefixed(&out->compression_methods)) {
    return EchStatus::kBadCompressionMethods;
  }
  if (out->compression_methods.size < 1) {
    return EchStatus::kBadCompressionMethods;
  }

  EchStatus st = parseExtensions(&r, &out->extensions);
  if (st != EchStatus::kOk) return st;
  st = detail::checkNoDuplicateExtensions(out->extensions);
  if (st != EchStatus::kOk) return st;

  if (consumed != nullptr) {
    *consumed = body.size - r.remaining();
  }
  if (!allow_trailing && !r.empty()) {
    return EchStatus::kTrailingGarbage;
  }
  return EchStatus::kOk;
}

EchStatus parseOuterEch(const Extension& ext, OuterEch* out) {
  Reader r(ext.data);
  if (!r.readU8(&out->message_type)) return EchStatus::kTruncated;
  if (out->message_type != kECHOuterMessage) {
    return EchStatus::kEchMessageType;
  }
  if (!r.readU8(&out->config_id)) return EchStatus::kTruncated;
  if (!r.readU16(&out->kem_id)) return EchStatus::kTruncated;

  ByteView suite_blob;
  if (!r.readU16LengthPrefixed(&suite_blob)) {
    return EchStatus::kEchBadCipherSuite;
  }
  if (suite_blob.size == 0 || (suite_blob.size % 4) != 0) {
    return EchStatus::kEchBadCipherSuite;
  }
  Reader sr(suite_blob);
  while (!sr.empty()) {
    HpkeCipherSuite s;
    if (!sr.readU16(&s.kdf_id) || !sr.readU16(&s.aead_id)) {
      return EchStatus::kEchBadCipherSuite;
    }
    out->suites.push_back(s);
  }

  if (!r.readU16LengthPrefixed(&out->enc)) return EchStatus::kEchBadEnc;
  if (out->enc.size == 0) return EchStatus::kEchBadEnc;
  if (!r.readU16LengthPrefixed(&out->payload)) {
    return EchStatus::kEchBadPayload;
  }
  if (out->payload.size == 0) return EchStatus::kEchBadPayload;
  if (!r.empty()) return EchStatus::kTrailingGarbage;
  return EchStatus::kOk;
}

bool extractHostName(const Extension& sni_ext, ByteView* host) {
  Reader r(sni_ext.data);
  ByteView list;
  if (!r.readU16LengthPrefixed(&list)) return false;
  Reader lr(list);
  while (!lr.empty()) {
    std::uint8_t name_type = 0;
    if (!lr.readU8(&name_type)) return false;
    ByteView name;
    if (!lr.readU16LengthPrefixed(&name)) return false;
    if (name_type == 0) {
      *host = name;
      return true;
    }
  }
  return false;
}

EchStatus checkInnerSupportedVersions(const ParsedClientHello& inner) {
  const Extension* sv =
      detail::findExtension(inner.extensions, kExtTypeSupportedVersions);
  if (sv == nullptr) return EchStatus::kTlsDowngrade;
  Reader r(sv->data);
  std::uint8_t count = 0;
  if (!r.readU8(&count)) return EchStatus::kTlsDowngrade;
  if (count == 0 || (count % 2) != 0) return EchStatus::kTlsDowngrade;
  bool has_tls13 = false;
  for (std::uint8_t i = 0; i < count / 2; ++i) {
    std::uint16_t version = 0;
    if (!r.readU16(&version)) return EchStatus::kTlsDowngrade;
    if (version <= kTlsLegacyVersion12) {
      return EchStatus::kTlsDowngrade;
    }
    if (version == kTls13Version) has_tls13 = true;
  }
  if (!r.empty()) return EchStatus::kTrailingGarbage;
  if (!has_tls13) return EchStatus::kTlsDowngrade;
  return EchStatus::kOk;
}

EchStatus checkInnerEchExtension(const ParsedClientHello& inner) {
  const Extension* ech =
      detail::findExtension(inner.extensions, kExtTypeECH);
  if (ech == nullptr) return EchStatus::kInnerEchMissing;
  if (ech->data.size != 1 || ech->data.data[0] != kECHInnerMessage) {
    return EchStatus::kInnerEchNotEmpty;
  }
  return EchStatus::kOk;
}

EchStatus reconstructInnerExtensions(
    const ParsedClientHello& outer, const ParsedClientHello& inner,
    std::vector<Extension>* rebuilt) {
  const Extension* outer_refs =
      detail::findExtension(inner.extensions, kExtTypeEchOuterExtensions);

  if (outer_refs == nullptr) {
    // RFC 9849 7.2: without an ech_outer_extensions list, the inner
    // ClientHello is used as-is; the inner may legitimately share extensions
    // such as supported_versions with the outer. Only duplicates within the
    // inner itself are rejected.
    *rebuilt = inner.extensions;
    return detail::checkNoDuplicateExtensions(*rebuilt);
  }

  Reader r(outer_refs->data);
  ByteView ref_blob;
  if (!r.readU16LengthPrefixed(&ref_blob)) {
    return EchStatus::kBadExtensions;
  }
  if ((ref_blob.size % 2) != 0) return EchStatus::kBadExtensions;
  std::vector<std::uint16_t> refs;
  Reader rr(ref_blob);
  while (!rr.empty()) {
    std::uint16_t t = 0;
    if (!rr.readU16(&t)) return EchStatus::kBadExtensions;
    refs.push_back(t);
  }
  if (!r.empty()) return EchStatus::kTrailingGarbage;
  if (refs.size() > 255) return EchStatus::kBadExtensions;

  for (std::size_t i = 0; i < refs.size(); ++i) {
    if (refs[i] == kExtTypeECH ||
        refs[i] == kExtTypeEchOuterExtensions) {
      return EchStatus::kOuterExtensionForbidden;
    }
    for (std::size_t j = i + 1; j < refs.size(); ++j) {
      if (refs[i] == refs[j]) {
        return EchStatus::kOuterExtensionDuplicate;
      }
    }
  }

  std::size_t cursor = 0;
  std::vector<Extension> borrowed;
  for (std::uint16_t ref : refs) {
    const Extension* match = nullptr;
    while (cursor < outer.extensions.size()) {
      if (outer.extensions[cursor].type == ref) {
        match = &outer.extensions[cursor];
        ++cursor;
        break;
      }
      ++cursor;
    }
    if (match == nullptr) {
      if (detail::findExtension(outer.extensions, ref) == nullptr) {
        return EchStatus::kOuterExtensionUnknown;
      }
      return EchStatus::kOuterExtensionOrder;
    }
    borrowed.push_back(*match);
  }

  rebuilt->clear();
  for (const Extension& e : inner.extensions) {
    if (e.type != kExtTypeEchOuterExtensions) rebuilt->push_back(e);
  }
  for (const Extension& e : borrowed) rebuilt->push_back(e);

  return detail::checkNoDuplicateExtensions(*rebuilt) == EchStatus::kOk
             ? EchStatus::kOk
             : EchStatus::kInnerDuplicateExtension;
}

}  // namespace

EchStatus parseClientHello(ByteView body, bool allow_trailing,
                           ParsedClientHello* out) {
  return detail::parseClientHelloImpl(body, allow_trailing, out, nullptr);
}

EchStatus parseTlsRecordClientHello(ByteView record, ByteView* outer_body,
                                    ByteView* record_spanning) {
  Reader r(record);
  std::uint8_t content_type = 0;
  if (!r.readU8(&content_type)) return EchStatus::kTruncated;
  if (content_type != kContentTypeHandshake) return EchStatus::kBadRecord;
  std::uint16_t legacy_record_version = 0;
  if (!r.readU16(&legacy_record_version)) return EchStatus::kTruncated;
  std::uint16_t record_len = 0;
  if (!r.readU16(&record_len)) return EchStatus::kTruncated;
  ByteView fragment;
  if (!r.readBytes(static_cast<std::size_t>(record_len), &fragment)) {
    return EchStatus::kTruncated;
  }
  if (record_spanning != nullptr) {
    *record_spanning = ByteView(
        record.data, static_cast<std::size_t>(r.pos() - record.data));
  }
  if (!r.empty()) return EchStatus::kTrailingGarbage;

  Reader hr(fragment);
  std::uint8_t msg_type = 0;
  if (!hr.readU8(&msg_type)) return EchStatus::kBadHandshake;
  if (msg_type != kHandshakeClientHello) {
    return EchStatus::kNotClientHello;
  }
  std::uint8_t b0 = 0, b1 = 0, b2 = 0;
  if (!hr.readU8(&b0) || !hr.readU8(&b1) || !hr.readU8(&b2)) {
    return EchStatus::kBadHandshake;
  }
  std::uint32_t hs_len =
      (static_cast<std::uint32_t>(b0) << 16) |
      (static_cast<std::uint32_t>(b1) << 8) |
      static_cast<std::uint32_t>(b2);
  ByteView body;
  if (!hr.readBytes(hs_len, &body)) return EchStatus::kBadHandshake;
  if (!hr.empty()) return EchStatus::kTrailingGarbage;
  *outer_body = body;
  return EchStatus::kOk;
}

std::vector<std::uint8_t> serializeClientHello(
    const ParsedClientHello& ch) {
  std::vector<std::uint8_t> body;
  appendU16(&body, ch.legacy_version);
  appendBytes(&body, ch.random);
  appendU8Prefixed(&body, ch.legacy_session_id);
  appendU16Prefixed(&body, ch.cipher_suites);
  appendU8Prefixed(&body, ch.compression_methods);

  std::vector<std::uint8_t> ext_block;
  for (const Extension& e : ch.extensions) {
    appendU16(&ext_block, e.type);
    appendU16Prefixed(&ext_block, e.data);
  }
  appendU16Prefixed(&body, ByteView(ext_block.data(), ext_block.size()));
  return body;
}

}  // namespace ech_verify
