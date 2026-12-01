#include "ech_verify_internal.h"

#include <algorithm>

namespace ech_verify {

using detail::Reader;

namespace {

constexpr std::uint8_t kHandshakeClientHello = 1;

std::vector<std::uint8_t> makeHpkeInfo() {
  static constexpr char kLabel[] = "tls ech";
  std::vector<std::uint8_t> info;
  info.reserve(8);
  info.insert(info.end(), kLabel, kLabel + 7);
  info.push_back(0x00);
  return info;
}

std::vector<std::uint8_t> buildHandshakeAad(ByteView outer_body) {
  std::vector<std::uint8_t> aad;
  aad.reserve(4 + outer_body.size);
  aad.push_back(kHandshakeClientHello);
  std::uint32_t len = static_cast<std::uint32_t>(outer_body.size);
  aad.push_back(static_cast<std::uint8_t>((len >> 16) & 0xff));
  aad.push_back(static_cast<std::uint8_t>((len >> 8) & 0xff));
  aad.push_back(static_cast<std::uint8_t>(len & 0xff));
  aad.insert(aad.end(), outer_body.data,
             outer_body.data + outer_body.size);
  return aad;
}

}  // namespace

VerifyResult verifyEch(ByteView ech_config_list, ByteView outer_record,
                       const VerifyOptions& options) {
  VerifyResult result;
  auto fail = [&result](EchStatus st, const std::string& detail) {
    result.status = st;
    result.detail = detail;
    return result;
  };

  if (options.decrypt_fn == nullptr) {
    return fail(EchStatus::kHpkeDecryptFailed,
                "no HPKE decrypt callback supplied");
  }

  std::vector<EchConfig> configs;
  EchStatus st = parseEchConfigList(
      ech_config_list, options.allow_unknown_hpke_ids, &configs);
  if (st != EchStatus::kOk) return fail(st, echStatusString(st));

  ByteView outer_body;
  st = parseTlsRecordClientHello(outer_record, &outer_body, nullptr);
  if (st != EchStatus::kOk) return fail(st, echStatusString(st));

  ParsedClientHello outer;
  st = parseClientHello(outer_body, false, &outer);
  if (st != EchStatus::kOk) return fail(st, echStatusString(st));
  if (outer.legacy_version != kTlsLegacyVersion12) {
    return fail(EchStatus::kBadLegacyVersion,
                "outer legacy_version must be 0x0303");
  }

  const Extension* outer_ech = nullptr;
  for (const Extension& e : outer.extensions) {
    if (e.type == kExtTypeECH) {
      if (outer_ech != nullptr) {
        return fail(EchStatus::kEchExtensionMultiple,
                    echStatusString(EchStatus::kEchExtensionMultiple));
      }
      outer_ech = &e;
    }
  }
  if (outer_ech == nullptr) {
    return fail(EchStatus::kEchExtensionMissing,
                echStatusString(EchStatus::kEchExtensionMissing));
  }

  detail::OuterEch ech;
  st = detail::parseOuterEch(*outer_ech, &ech);
  if (st != EchStatus::kOk) return fail(st, echStatusString(st));

  const EchConfig* config = nullptr;
  for (const EchConfig& c : configs) {
    if (c.config_id == ech.config_id) {
      config = &c;
      break;
    }
  }
  if (config == nullptr) {
    return fail(EchStatus::kNoMatchingConfigId,
                echStatusString(EchStatus::kNoMatchingConfigId));
  }
  if (config->kem_id != ech.kem_id) {
    return fail(EchStatus::kEchBadCipherSuite,
                "outer KEM id does not match ECHConfig");
  }

  const HpkeCipherSuite* chosen = nullptr;
  for (const HpkeCipherSuite& offered : ech.suites) {
    for (const HpkeCipherSuite& supported : config->cipher_suites) {
      if (offered.kdf_id == supported.kdf_id &&
          offered.aead_id == supported.aead_id) {
        chosen = &offered;
        break;
      }
    }
    if (chosen != nullptr) break;
  }
  if (chosen == nullptr) {
    return fail(EchStatus::kEchBadCipherSuite,
                "no common ECH HPKE cipher suite");
  }

  const Extension* outer_sni_ext =
      detail::findExtension(outer.extensions, kExtTypeServerName);
  if (outer_sni_ext == nullptr) {
    return fail(EchStatus::kOuterSniMissing,
                echStatusString(EchStatus::kOuterSniMissing));
  }
  ByteView outer_sni;
  if (!detail::extractHostName(*outer_sni_ext, &outer_sni)) {
    return fail(EchStatus::kOuterSniMissing, "malformed outer SNI");
  }
  ByteView public_name(
      reinterpret_cast<const std::uint8_t*>(config->public_name.data()),
      config->public_name.size());
  if (!detail::caseInsensitiveAsciiEqual(outer_sni, public_name)) {
    return fail(EchStatus::kOuterSniMismatch,
                echStatusString(EchStatus::kOuterSniMismatch));
  }

  std::vector<std::uint8_t> info = makeHpkeInfo();
  std::vector<std::uint8_t> aad = buildHandshakeAad(outer_body);
  HpkeDecryptRequest request;
  request.config = config;
  request.kem_id = config->kem_id;
  request.kdf_id = chosen->kdf_id;
  request.aead_id = chosen->aead_id;
  request.enc = ech.enc;
  request.aead_encrypted_ch = ech.payload;
  request.key_config = config->raw_key_config;
  request.info = ByteView(info.data(), info.size());
  request.aad = ByteView(aad.data(), aad.size());

  if (!options.decrypt_fn(options.decrypt_context, request,
                          &result.plaintext)) {
    return fail(EchStatus::kHpkeDecryptFailed,
                echStatusString(EchStatus::kHpkeDecryptFailed));
  }

  ParsedClientHello inner;
  std::size_t inner_consumed = 0;
  st = detail::parseClientHelloImpl(
      ByteView(result.plaintext.data(), result.plaintext.size()), true,
      &inner, &inner_consumed);
  if (st != EchStatus::kOk) {
    return fail(st == EchStatus::kTruncated ? EchStatus::kInnerTruncated
                                            : st,
                echStatusString(st));
  }

  if (inner.legacy_version != kTlsLegacyVersion12) {
    return fail(EchStatus::kInnerLegacyVersion,
                echStatusString(EchStatus::kInnerLegacyVersion));
  }
  if (inner.legacy_session_id.size != 0) {
    return fail(EchStatus::kInnerSessionIdNotEmpty,
                echStatusString(EchStatus::kInnerSessionIdNotEmpty));
  }
  for (std::size_t i = inner_consumed; i < result.plaintext.size(); ++i) {
    if (result.plaintext[i] != 0x00) {
      return fail(EchStatus::kBadPadding,
                  echStatusString(EchStatus::kBadPadding));
    }
  }

  st = detail::checkInnerEchExtension(inner);
  if (st != EchStatus::kOk) return fail(st, echStatusString(st));
  st = detail::checkInnerSupportedVersions(inner);
  if (st != EchStatus::kOk) return fail(st, echStatusString(st));

  ParsedClientHello reconstructed = inner;
  st = detail::reconstructInnerExtensions(outer, inner,
                                          &reconstructed.extensions);
  if (st != EchStatus::kOk) return fail(st, echStatusString(st));

  // Inherit the outer legacy_session_id (the inner value must be empty).
  reconstructed.legacy_session_id = outer.legacy_session_id;
  reconstructed.reconstructed = true;
  result.reconstructed_inner = serializeClientHello(reconstructed);
  result.inner = reconstructed;
  result.selected_config = config;
  result.status = EchStatus::kOk;
  return result;
}

}  // namespace ech_verify
