#include "ech_verify_internal.h"

#include <algorithm>
#include <cstring>

namespace ech_verify {

using detail::Reader;

// ---- Status text ----------------------------------------------------------

const char* echStatusString(EchStatus status) noexcept {
  switch (status) {
    case EchStatus::kOk: return "ok";
    case EchStatus::kTruncated: return "message truncated";
    case EchStatus::kTrailingGarbage: return "trailing garbage bytes";
    case EchStatus::kLengthOverflow: return "length field exceeds buffer";
    case EchStatus::kBadConfigVersion: return "unsupported ECHConfig version";
    case EchStatus::kBadConfigLength: return "malformed ECHConfig length";
    case EchStatus::kEmptyConfigList: return "empty ECHConfigList";
    case EchStatus::kUnsupportedKem: return "HPKE KEM id not on whitelist";
    case EchStatus::kUnsupportedKdf: return "HPKE KDF id not on whitelist";
    case EchStatus::kUnsupportedAead: return "HPKE AEAD id not on whitelist";
    case EchStatus::kBadHpkeSuite: return "invalid HPKE cipher suite";
    case EchStatus::kBadMaximumNameLength: return "invalid maximum_name_length";
    case EchStatus::kBadPublicName: return "invalid public_name DNS name";
    case EchStatus::kNoMatchingConfigId: return "no ECHConfig matches config_id";
    case EchStatus::kBadRecord: return "malformed TLS record";
    case EchStatus::kBadHandshake: return "malformed TLS handshake message";
    case EchStatus::kNotClientHello: return "handshake message is not ClientHello";
    case EchStatus::kBadLegacyVersion: return "bad legacy_version";
    case EchStatus::kBadRandomLength: return "bad random length";
    case EchStatus::kBadSessionId: return "bad legacy_session_id";
    case EchStatus::kBadCipherSuites: return "bad cipher_suites";
    case EchStatus::kBadCompressionMethods: return "bad compression_methods";
    case EchStatus::kBadExtensions: return "bad extensions block";
    case EchStatus::kDuplicateExtension: return "duplicate extension type";
    case EchStatus::kEchExtensionMissing: return "encrypted_client_hello extension missing";
    case EchStatus::kEchExtensionMultiple: return "multiple ECH extensions";
    case EchStatus::kEchMessageType: return "bad ECH message type";
    case EchStatus::kEchBadCipherSuite: return "ECH cipher_suite unsupported by config";
    case EchStatus::kEchBadEnc: return "bad ECH enc field";
    case EchStatus::kEchBadPayload: return "bad ECH payload field";
    case EchStatus::kOuterSniMismatch: return "outer SNI does not match public_name";
    case EchStatus::kOuterSniMissing: return "outer ClientHello has no SNI";
    case EchStatus::kHpkeDecryptFailed: return "HPKE AEAD decryption failed";
    case EchStatus::kInnerTruncated: return "EncodedClientHelloInner truncated";
    case EchStatus::kInnerLegacyVersion: return "inner legacy_version must be 0x0303";
    case EchStatus::kInnerSessionIdNotEmpty:
      return "inner legacy_session_id must be empty";
    case EchStatus::kInnerEchMissing:
      return "inner ClientHello must contain inner ECH extension";
    case EchStatus::kInnerEchNotEmpty:
      return "inner ECH extension must be empty";
    case EchStatus::kInnerDuplicateExtension:
      return "duplicate extension in reconstructed inner";
    case EchStatus::kTlsDowngrade:
      return "inner supported_versions permits TLS 1.2 or lower";
    case EchStatus::kOuterExtensionUnknown:
      return "ech_outer_extensions references unknown outer extension";
    case EchStatus::kOuterExtensionOrder:
      return "ech_outer_extensions order differs from outer";
    case EchStatus::kOuterExtensionDuplicate:
      return "duplicate entry in ech_outer_extensions";
    case EchStatus::kOuterExtensionForbidden:
      return "ech_outer_extensions references a forbidden extension";
    case EchStatus::kInnerOuterExtensionConflict:
      return "inner and outer share a non-ECH extension";
    case EchStatus::kBadPadding: return "inner padding contains a non-zero byte";
  }
  return "unknown error";
}

// ---- HPKE identifier whitelist (RFC 9180) ---------------------------------

bool isKnownKemId(std::uint16_t kem_id) noexcept {
  switch (kem_id) {
    case 0x0010:  // DHKEM(P-256, HKDF-SHA256)
    case 0x0011:  // DHKEM(P-384, HKDF-SHA384)
    case 0x0012:  // DHKEM(P-521, HKDF-SHA512)
    case 0x0020:  // DHKEM(X25519, HKDF-SHA256)
    case 0x0021:  // DHKEM(X448, HKDF-SHA512)
      return true;
    default:
      return false;
  }
}

bool isKnownKdfId(std::uint16_t kdf_id) noexcept {
  switch (kdf_id) {
    case 0x0001:  // HKDF-SHA256
    case 0x0002:  // HKDF-SHA384
    case 0x0003:  // HKDF-SHA512
      return true;
    default:
      return false;
  }
}

bool isKnownAeadId(std::uint16_t aead_id) noexcept {
  switch (aead_id) {
    case 0x0001:  // AES-128-GCM
    case 0x0002:  // AES-256-GCM
    case 0x0003:  // ChaCha20Poly1305
      return true;
    default:
      return false;  // 0x0000 is "no AEAD" and is never valid for ECH
  }
}

// ---- Small shared helpers -------------------------------------------------

namespace detail {

bool caseInsensitiveAsciiEqual(ByteView a, ByteView b) noexcept {
  if (a.size != b.size) return false;
  for (std::size_t i = 0; i < a.size; ++i) {
    auto lower = [](std::uint8_t c) -> std::uint8_t {
      return (c >= 'A' && c <= 'Z')
                 ? static_cast<std::uint8_t>(c - 'A' + 'a')
                 : c;
    };
    if (lower(a.data[i]) != lower(b.data[i])) return false;
  }
  return true;
}

// RFC 1035 "preferred name syntax": labels of letters/digits/hyphen, not
// starting or ending with a hyphen, separated by dots, no leading/trailing
// dot, total length 1..253 and per-label length 1..63.
bool isValidDnsName(ByteView name) noexcept {
  if (name.size == 0 || name.size > 253) return false;
  std::size_t label_len = 0;
  for (std::size_t i = 0; i < name.size; ++i) {
    std::uint8_t c = name.data[i];
    if (c == '.') {
      if (label_len == 0 || label_len > 63) return false;
      label_len = 0;
      continue;
    }
    bool is_digit = c >= '0' && c <= '9';
    bool is_alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    bool is_hyphen = c == '-';
    if (!(is_digit || is_alpha || is_hyphen)) return false;
    if (is_hyphen && (label_len == 0)) return false;  // label starts with '-'
    ++label_len;
    if (label_len > 63) return false;
  }
  if (label_len == 0) return false;  // trailing dot
  return true;
}

const Extension* findExtension(const std::vector<Extension>& exts,
                               std::uint16_t type) noexcept {
  for (const Extension& e : exts) {
    if (e.type == type) return &e;
  }
  return nullptr;
}

EchStatus checkNoDuplicateExtensions(
    const std::vector<Extension>& exts) noexcept {
  for (std::size_t i = 0; i < exts.size(); ++i) {
    for (std::size_t j = i + 1; j < exts.size(); ++j) {
      if (exts[i].type == exts[j].type) {
        return EchStatus::kDuplicateExtension;
      }
    }
  }
  return EchStatus::kOk;
}

}  // namespace detail

// ---- ECHConfigList parsing ------------------------------------------------

namespace {

EchStatus parseHpkeKeyConfig(Reader* r, bool allow_unknown, EchConfig* cfg,
                             const std::uint8_t** key_config_end) {
  if (!r->readU8(&cfg->config_id)) return EchStatus::kTruncated;
  if (!r->readU16(&cfg->kem_id)) return EchStatus::kTruncated;
  if (!allow_unknown && !isKnownKemId(cfg->kem_id)) {
    return EchStatus::kUnsupportedKem;
  }
  ByteView pub;
  if (!r->readU16LengthPrefixed(&pub)) return EchStatus::kTruncated;
  if (pub.size == 0) return EchStatus::kBadConfigLength;
  cfg->raw_public_key = pub;
  *key_config_end = r->pos();

  return EchStatus::kOk;
}

}  // namespace

EchStatus parseEchConfigList(ByteView list, bool allow_unknown_hpke_ids,
                             std::vector<EchConfig>* out) {
  out->clear();
  Reader outer(list);
  ByteView configs_blob;
  if (!outer.readU16LengthPrefixed(&configs_blob)) {
    return EchStatus::kTruncated;
  }
  if (!outer.empty()) return EchStatus::kTrailingGarbage;
  if (configs_blob.size == 0) return EchStatus::kEmptyConfigList;

  Reader r(configs_blob);
  while (!r.empty()) {
    std::uint16_t version = 0;
    if (!r.readU16(&version)) return EchStatus::kTruncated;
    if (version != kECHVersionDraft14) {
      return EchStatus::kBadConfigVersion;
    }
    ByteView config_contents;
    if (!r.readU16LengthPrefixed(&config_contents)) {
      return EchStatus::kBadConfigLength;
    }
    Reader cr(config_contents);
    EchConfig cfg;

    const std::uint8_t* key_config_start = cr.pos();
    const std::uint8_t* key_config_end = nullptr;
    EchStatus st = parseHpkeKeyConfig(&cr, allow_unknown_hpke_ids, &cfg,
                                      &key_config_end);
    if (st != EchStatus::kOk) return st;

    // CipherSuites: u16 length, then repeated { kdf u16, aead u16 }.
    ByteView suites_blob;
    if (!cr.readU16LengthPrefixed(&suites_blob)) {
      return EchStatus::kTruncated;
    }
    if (suites_blob.size == 0 || (suites_blob.size % 4) != 0) {
      return EchStatus::kBadHpkeSuite;
    }
    Reader sr(suites_blob);
    while (!sr.empty()) {
      HpkeCipherSuite suite;
      if (!sr.readU16(&suite.kdf_id) || !sr.readU16(&suite.aead_id)) {
        return EchStatus::kTruncated;
      }
      if (!allow_unknown_hpke_ids) {
        if (!isKnownKdfId(suite.kdf_id)) return EchStatus::kUnsupportedKdf;
        if (!isKnownAeadId(suite.aead_id)) return EchStatus::kUnsupportedAead;
      }
      cfg.cipher_suites.push_back(suite);
    }

    if (!cr.readU8(&cfg.maximum_name_length)) {
      return EchStatus::kTruncated;
    }

    ByteView public_name;
    if (!cr.readU8LengthPrefixed(&public_name)) {
      return EchStatus::kTruncated;
    }
    if (!detail::isValidDnsName(public_name)) {
      return EchStatus::kBadPublicName;
    }
    cfg.public_name.assign(public_name.data,
                           public_name.data + public_name.size);

    // ECHConfig extensions: u16 length, then standard extension entries.
    ByteView cfg_ext_blob;
    if (!cr.readU16LengthPrefixed(&cfg_ext_blob)) {
      return EchStatus::kTruncated;
    }
    Reader er(cfg_ext_blob);
    while (!er.empty()) {
      Extension e;
      if (!er.readU16(&e.type)) return EchStatus::kTruncated;
      if (!er.readU16LengthPrefixed(&e.data)) return EchStatus::kTruncated;
      cfg.extensions.push_back(e);
    }
    if (!cr.empty()) return EchStatus::kTrailingGarbage;

    // Raw HpkeKeyConfig = config_id + kem_id + public_key, ending exactly
    // before the cipher-suite length prefix.
    cfg.raw_key_config =
        ByteView(key_config_start,
                 static_cast<std::size_t>(key_config_end - key_config_start));

    out->push_back(std::move(cfg));
  }

  return EchStatus::kOk;
}

}  // namespace ech_verify
