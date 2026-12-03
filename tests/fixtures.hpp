#pragma once

// Self-contained test fixtures for scepauth.
//
// The library treats digest and signature verification as injected
// callbacks, so the unit tests supply:
//   * a real, independently implemented SHA-256 (known-answer tested);
//   * a deterministic "test crypto double" key/sign/verify convention that
//     is key-aware (a signature made by key A never verifies under key B's
//     SPKI) and feeds the exact DER bytes the library parses.
// All DER (CSR, X.509 certificate, CMS SignedData / pkiMessage) is built
// with the library's own DerWriter, exercising the same encoding contract.

#include "scep/scep.hpp"

#include <ctime>
#include <map>
#include <string>
#include <vector>

namespace scep_test {

using namespace scep;

// ---------------------------------------------------------------------------
// Minimal SHA-256 (FIPS 180-4), zero dependencies.
// ---------------------------------------------------------------------------

inline Bytes sha256(ByteView data) {
  static const std::uint32_t kK[64] = {
      0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
      0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
      0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
      0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
      0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
      0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
      0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
      0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
      0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
      0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
      0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

  std::uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};

  Bytes message(data.data(), data.data() + data.size());
  const std::uint64_t bitLength = static_cast<std::uint64_t>(message.size()) * 8;
  message.push_back(0x80);
  while (message.size() % 64 != 56) message.push_back(0x00);
  for (int i = 7; i >= 0; --i)
    message.push_back(static_cast<std::uint8_t>((bitLength >> (8 * i)) & 0xFF));

  auto rotr = [](std::uint32_t value, unsigned bits) {
    return (value >> bits) | (value << (32 - bits));
  };

  for (std::size_t block = 0; block < message.size(); block += 64) {
    std::uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
      w[i] = (static_cast<std::uint32_t>(message[block + 4 * i]) << 24) |
             (static_cast<std::uint32_t>(message[block + 4 * i + 1]) << 16) |
             (static_cast<std::uint32_t>(message[block + 4 * i + 2]) << 8) |
             static_cast<std::uint32_t>(message[block + 4 * i + 3]);
    }
    for (int i = 16; i < 64; ++i) {
      std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    std::uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
      std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      std::uint32_t ch = (e & f) ^ (~e & g);
      std::uint32_t t1 = hh + s1 + ch + kK[i] + w[i];
      std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      std::uint32_t t2 = s0 + maj;
      hh = g;
      g = f;
      f = e;
      e = d + t1;
      d = c;
      c = b;
      b = a;
      a = t1 + t2;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
  }

  Bytes digest(32);
  for (int i = 0; i < 8; ++i) {
    digest[4 * i] = static_cast<std::uint8_t>((h[i] >> 24) & 0xFF);
    digest[4 * i + 1] = static_cast<std::uint8_t>((h[i] >> 16) & 0xFF);
    digest[4 * i + 2] = static_cast<std::uint8_t>((h[i] >> 8) & 0xFF);
    digest[4 * i + 3] = static_cast<std::uint8_t>(h[i] & 0xFF);
  }
  return digest;
}

inline std::string sha256Hex(ByteView data) { return toHex(sha256(data)); }

// ---------------------------------------------------------------------------
// Deterministic key + verification double.
// ---------------------------------------------------------------------------

struct TestKey {
  Bytes seed;
  Bytes publicValue;  // 32-byte public fingerprint embedded in the SPKI
  Bytes spkiDer;

  Bytes sign(ByteView tbs) const {
    Bytes material = concatBytes({ByteView(publicValue), tbs});
    Bytes digest = sha256(ByteView(material));
    Bytes signature;
    signature.reserve(36);
    signature.insert(signature.end(), {'T', 'S', 'I', 'G'});
    signature.insert(signature.end(), digest.begin(), digest.end());
    return signature;
  }
};

struct TestCrypto {
  std::map<std::string, Bytes> publicBySpkiHex;

  TestKey makeKey(std::uint64_t seedValue) {
    TestKey key;
    key.seed.resize(8);
    for (int i = 0; i < 8; ++i)
      key.seed[i] = static_cast<std::uint8_t>((seedValue >> (8 * i)) & 0xFF);
    key.publicValue = sha256(concatBytes({ByteView(key.seed), ByteView("test-key-pk")}));

    Bytes keyBlob;
    keyBlob.insert(keyBlob.end(), {'T', 'K', '1'});
    keyBlob.insert(keyBlob.end(), key.publicValue.begin(), key.publicValue.end());

    DerWriter writer;
    writer.writeSequence([&](DerWriter& spki) {
      spki.writeSequence([&](DerWriter& algorithm) {
        algorithm.writeOid(oid::RSA_ENCRYPTION);
        algorithm.writeNull();
      });
      spki.writeBitString(ByteView(keyBlob), 0);
    });
    key.spkiDer = writer.take();
    publicBySpkiHex[toHex(ByteView(key.spkiDer))] = key.publicValue;
    return key;
  }

  bool digest(const std::string& algorithmOid, ByteView data, Bytes& out) const {
    if (algorithmOid == oid::SHA256) {
      out = sha256(data);
      return true;
    }
    return false;
  }

  bool verify(const std::string& /*sigAlgOid*/, ByteView signedData,
              ByteView signature, ByteView spkiDer) const {
    auto it = publicBySpkiHex.find(toHex(spkiDer));
    if (it == publicBySpkiHex.end()) return false;
    if (signature.size() != 36) return false;
    if (signature[0] != 'T' || signature[1] != 'S' || signature[2] != 'I' ||
        signature[3] != 'G')
      return false;
    Bytes material = concatBytes({ByteView(it->second), signedData});
    Bytes expected = sha256(ByteView(material));
    return constantTimeEqual(signature.slice(4, 32), ByteView(expected));
  }

  CryptoCallbacks callbacks() {
    CryptoCallbacks crypto;
    crypto.digest = [this](const std::string& oid, ByteView data, Bytes& out) {
      return this->digest(oid, data, out);
    };
    crypto.verify = [this](const std::string& alg, ByteView data, ByteView sig,
                           ByteView spki) {
      return this->verify(alg, data, sig, spki);
    };
    crypto.rng = [](std::size_t count, Bytes& out) {
      static std::uint64_t counter = 0x5eed1234ULL;
      out.resize(count);
      for (std::size_t i = 0; i < count; ++i) {
        counter = counter * 6364136223846793005ULL + 1;
        out[i] = static_cast<std::uint8_t>(counter >> 33);
      }
      return true;
    };
    return crypto;
  }
};

// Deterministic 16-byte nonce source for request fixtures.
struct NonceSeq {
  std::uint64_t counter = 0x0100;
  Bytes next() {
    ++counter;
    Bytes nonce(16, 0);
    for (std::size_t i = 0; i < 16; ++i)
      nonce[i] = static_cast<std::uint8_t>((counter >> ((i % 8) * 8)) & 0xFF);
    return nonce;
  }
};

// ---------------------------------------------------------------------------
// DER builders for names, SANs, CSRs, certificates and pkiMessages.
// ---------------------------------------------------------------------------

using NameSpec = std::vector<std::pair<std::string, std::string>>;

inline NameSpec nameWithCn(const std::string& cn,
                           const std::string& organization = "Example-Corp") {
  return {{oid::COUNTRY, "CN"}, {oid::ORGANIZATION, organization},
          {oid::COMMON_NAME, cn}};
}

inline Bytes buildNameDer(const NameSpec& name, std::uint8_t stringTag = 0x0C) {
  DerWriter writer;
  writer.writeSequence([&](DerWriter& nameSeq) {
    for (const auto& nameAttribute : name) {
      const std::string& oidValue = nameAttribute.first;
      const std::string& value = nameAttribute.second;
      nameSeq.writeSet([&](DerWriter& rdn) {
        rdn.writeSequence([&](DerWriter& atv) {
          atv.writeOid(oidValue);
          atv.writeString(stringTag, value);
        });
      });
    }
  });
  return writer.take();
}

struct SanSpec {
  std::uint8_t kind = 2;  // 2 = dNSName
  std::string text;
  Bytes ip;

  static SanSpec dns(const std::string& name) {
    SanSpec spec;
    spec.kind = 2;
    spec.text = name;
    return spec;
  }
  static SanSpec email(const std::string& address) {
    SanSpec spec;
    spec.kind = 1;
    spec.text = address;
    return spec;
  }
  static SanSpec uri(const std::string& uri) {
    SanSpec spec;
    spec.kind = 6;
    spec.text = uri;
    return spec;
  }
  static SanSpec ipv4(std::uint8_t a, std::uint8_t b, std::uint8_t c,
                      std::uint8_t d) {
    SanSpec spec;
    spec.kind = 7;
    spec.ip = {a, b, c, d};
    return spec;
  }
  static SanSpec registeredOid(const std::string& dotted) {
    SanSpec spec;
    spec.kind = 8;
    spec.text = dotted;
    return spec;
  }
};

inline Bytes buildSanGeneralNamesDer(const std::vector<SanSpec>& sans) {
  DerWriter writer;
  writer.writeSequence([&](DerWriter& names) {
    for (const SanSpec& san : sans) {
      if (san.kind == 7) {
        names.writeTlv(0x87, ByteView(san.ip));
      } else if (san.kind == 8) {
        Bytes encodedOid = encodeOid(san.text);
        names.writeTlv(0x88, ByteView(encodedOid));
      } else {
        names.writeTlv(
            static_cast<std::uint8_t>(0x80 | san.kind),
            ByteView(reinterpret_cast<const std::uint8_t*>(san.text.data()),
                     san.text.size()));
      }
    }
  });
  return writer.take();
}

// Returns the Extensions SEQUENCE TLV containing a single SAN extension.
inline Bytes buildSanExtensionsDer(const std::vector<SanSpec>& sans) {
  Bytes generalNames = buildSanGeneralNamesDer(sans);
  DerWriter extension;
  extension.writeSequence([&](DerWriter& ext) {
    ext.writeOid(oid::SUBJECT_ALT_NAME);
    ext.writeOctetString(ByteView(generalNames));
  });
  Bytes extensionTlv = extension.take();
  DerWriter extensions;
  extensions.writeSequence([&](DerWriter& seq) {
    seq.writeRaw(ByteView(extensionTlv));
  });
  return extensions.take();
}

inline Bytes valueTlvInteger(int value) {
  DerWriter writer;
  writer.writeInteger(static_cast<std::int64_t>(value));
  return writer.take();
}

inline Bytes valueTlvOctet(const Bytes& value) {
  DerWriter writer;
  writer.writeOctetString(ByteView(value));
  return writer.take();
}

inline Bytes valueTlvOid(const std::string& dotted) {
  DerWriter writer;
  writer.writeOid(dotted);
  return writer.take();
}

inline Bytes valueTlvString(std::uint8_t tag, const std::string& value) {
  DerWriter writer;
  writer.writeString(tag, value);
  return writer.take();
}

// Builds one CMS Attribute SEQUENCE { OID, SET { valueTlv } }.
inline Bytes buildAttribute(const std::string& oid, const Bytes& valueTlv) {
  DerWriter writer;
  writer.writeSequence([&](DerWriter& attribute) {
    attribute.writeOid(oid);
    attribute.writeSet([&](DerWriter& values) {
      values.writeRaw(ByteView(valueTlv));
    });
  });
  return writer.take();
}

inline void writeAlgorithmIdentifier(DerWriter& writer,
                                     const std::string& algorithmOid,
                                     bool withNullParameters = true) {
  writer.writeSequence([&](DerWriter& algorithm) {
    algorithm.writeOid(algorithmOid);
    if (withNullParameters) algorithm.writeNull();
  });
}

inline Bytes buildCsrDer(const TestKey& key, const NameSpec& subject,
                         const std::vector<SanSpec>& sans,
                         const std::string& challengePassword,
                         const std::string& signatureOid =
                             oid::SHA256_WITH_RSA,
                         bool validSignature = true,
                         std::uint8_t nameStringTag = 0x0C,
                         bool duplicateChallengePassword = false) {
  Bytes subjectDer = buildNameDer(subject, nameStringTag);
  Bytes extensionsDer =
      sans.empty() ? Bytes{} : buildSanExtensionsDer(sans);

  DerWriter cri;
  cri.writeSequence([&](DerWriter& info) {
    info.writeInteger(0);  // CertificationRequestInfo.version v0
    info.writeRaw(ByteView(subjectDer));
    info.writeRaw(ByteView(key.spkiDer));

    DerWriter attributes;
    if (!challengePassword.empty()) {
      Bytes passwordAttr = buildAttribute(
          oid::CHALLENGE_PASSWORD,
          valueTlvString(0x0C, challengePassword));
      attributes.writeRaw(ByteView(passwordAttr));
      if (duplicateChallengePassword)
        attributes.writeRaw(ByteView(passwordAttr));
    }
    if (!extensionsDer.empty()) {
      Bytes extensionRequestAttr =
          buildAttribute(oid::EXTENSION_REQUEST, extensionsDer);
      attributes.writeRaw(ByteView(extensionRequestAttr));
    }
    info.writeTlv(0xA0, attributes.view());
  });
  Bytes criDer = cri.take();

  Bytes signature = key.sign(ByteView(criDer));
  if (!validSignature && !signature.empty()) signature[0] ^= 0xFF;

  DerWriter csr;
  csr.writeSequence([&](DerWriter& request) {
    request.writeRaw(ByteView(criDer));
    writeAlgorithmIdentifier(request, signatureOid);
    request.writeBitString(ByteView(signature), 0);
  });
  return csr.take();
}

struct CertSpec {
  NameSpec subject;
  NameSpec issuer;
  TestKey subjectKey;
  TestKey issuerKey;  // signs the certificate (CA or issuing key)
  std::uint64_t serial = 1;
  std::int64_t notBefore = 0;
  std::int64_t notAfter = 0;
  std::vector<SanSpec> sans;
  std::string signatureOid = oid::SHA256_WITH_RSA;
  bool validSignature = true;
  bool includeSanExtension = true;
};

inline void writeX509Time(DerWriter& writer, std::int64_t unixSeconds) {
  std::time_t timer = static_cast<std::time_t>(unixSeconds);
  std::tm broken{};
  gmtime_r(&timer, &broken);
  char buffer[32];
  if (broken.tm_year + 1900 < 2050 && broken.tm_year + 1900 >= 1950) {
    std::snprintf(buffer, sizeof(buffer), "%02d%02d%02d%02d%02d%02dZ",
                  broken.tm_year % 100, broken.tm_mon + 1, broken.tm_mday,
                  broken.tm_hour, broken.tm_min, broken.tm_sec);
    writer.writeString(0x17, buffer);
  } else {
    std::snprintf(buffer, sizeof(buffer), "%04d%02d%02d%02d%02d%02dZ",
                  broken.tm_year + 1900, broken.tm_mon + 1, broken.tm_mday,
                  broken.tm_hour, broken.tm_min, broken.tm_sec);
    writer.writeString(0x18, buffer);
  }
}

inline Bytes buildCertDer(const CertSpec& spec) {
  Bytes subjectDer = buildNameDer(spec.subject);
  Bytes issuerDer = buildNameDer(spec.issuer);

  DerWriter validity;
  validity.writeSequence([&](DerWriter& times) {
    writeX509Time(times, spec.notBefore);
    writeX509Time(times, spec.notAfter);
  });
  Bytes validityDer = validity.take();

  Bytes extensionsDer;
  if (spec.includeSanExtension && !spec.sans.empty())
    extensionsDer = buildSanExtensionsDer(spec.sans);

  Bytes serialBytes;
  for (int i = 7; i >= 0; --i)
    serialBytes.push_back(
        static_cast<std::uint8_t>((spec.serial >> (8 * i)) & 0xFF));

  DerWriter tbs;
  tbs.writeSequence([&](DerWriter& tbsSeq) {
    tbsSeq.writeExplicit(0, [&](DerWriter& version) {
      version.writeInteger(2);  // v3
    });
    tbsSeq.writeUnsignedInteger(ByteView(serialBytes));
    writeAlgorithmIdentifier(tbsSeq, spec.signatureOid);
    tbsSeq.writeRaw(ByteView(issuerDer));
    tbsSeq.writeRaw(ByteView(validityDer));
    tbsSeq.writeRaw(ByteView(subjectDer));
    tbsSeq.writeRaw(ByteView(spec.subjectKey.spkiDer));
    if (!extensionsDer.empty()) {
      tbsSeq.writeExplicit(3, [&](DerWriter& extensions) {
        extensions.writeRaw(ByteView(extensionsDer));
      });
    }
  });
  Bytes tbsDer = tbs.take();

  Bytes signature = spec.issuerKey.sign(ByteView(tbsDer));
  if (!spec.validSignature && !signature.empty()) signature[0] ^= 0xFF;

  DerWriter certificate;
  certificate.writeSequence([&](DerWriter& certSeq) {
    certSeq.writeRaw(ByteView(tbsDer));
    writeAlgorithmIdentifier(certSeq, spec.signatureOid);
    certSeq.writeBitString(ByteView(signature), 0);
  });
  return certificate.take();
}

struct PkiMessageSpec {
  int messageType = static_cast<int>(MessageType::PKCSReq);
  Bytes transactionId;
  bool transactionIdTextEncoded = false;  // PrintableString instead of OCTET
  bool numericTextEncoded = false;        // PrintableString decimal for ints
  Bytes senderNonce;
  bool includeRecipientNonce = false;
  Bytes recipientNonce;
  bool includePkiStatus = false;
  int pkiStatus = static_cast<int>(PkiStatus::Pending);
  bool includeFailInfo = false;
  int failInfo = 0;
  Bytes eContent;
  bool includeEContent = true;
  const TestKey* signerKey = nullptr;
  std::string signatureOid = oid::SHA256_WITH_RSA;
  std::string digestOid = oid::SHA256;
  const std::vector<Bytes>* certificateBag = nullptr;
  // Default to subjectKeyIdentifier: enrollment/poll messages carry no
  // signer certificate bag and are resolved against the CSR/transaction key.
  // Renewal fixtures explicitly select issuerAndSerialNumber.
  int sidKind = 1;  // 0 = issuerAndSerialNumber, 1 = subjectKeyIdentifier
  NameSpec sidIssuer;
  std::uint64_t sidSerial = 1;
  Bytes sidKeyId;
  bool corruptOuterSignature = false;
  bool includeCmsDigestAttributes = true;
  bool duplicateTransactionId = false;
  // If non-empty, used as the complete value TLV for messageType (e.g. a
  // BOOLEAN TLV to exercise tag-mismatch rejection).
  Bytes messageTypeValueOverride;
};

inline Bytes buildPkiMessageDer(const PkiMessageSpec& spec) {
  DerWriter attributes;

  if (spec.includeCmsDigestAttributes) {
    Bytes contentTypeAttr = buildAttribute(
        oid::CMS_CONTENT_TYPE, valueTlvOid(oid::CMS_DATA));
    attributes.writeRaw(ByteView(contentTypeAttr));
    Bytes contentDigest = sha256(ByteView(spec.eContent));
    Bytes messageDigestAttr =
        buildAttribute(oid::CMS_MESSAGE_DIGEST, valueTlvOctet(contentDigest));
    attributes.writeRaw(ByteView(messageDigestAttr));
  }

  if (!spec.transactionId.empty()) {
    Bytes valueTlv = spec.transactionIdTextEncoded
                         ? valueTlvString(
                               0x13,
                               std::string(reinterpret_cast<const char*>(
                                                spec.transactionId.data()),
                                            spec.transactionId.size()))
                         : valueTlvOctet(spec.transactionId);
    Bytes attr = buildAttribute(oid::SCEP_TRANSACTION_ID, valueTlv);
    attributes.writeRaw(ByteView(attr));
    if (spec.duplicateTransactionId) attributes.writeRaw(ByteView(attr));
  }

  {
    Bytes valueTlv;
    if (!spec.messageTypeValueOverride.empty()) {
      valueTlv = spec.messageTypeValueOverride;
    } else if (spec.numericTextEncoded) {
      valueTlv = valueTlvString(0x13, std::to_string(spec.messageType));
    } else {
      valueTlv = valueTlvInteger(spec.messageType);
    }
    Bytes attr = buildAttribute(oid::SCEP_MESSAGE_TYPE, valueTlv);
    attributes.writeRaw(ByteView(attr));
  }

  if (spec.includePkiStatus) {
    Bytes valueTlv = spec.numericTextEncoded
                         ? valueTlvString(0x13, std::to_string(spec.pkiStatus))
                         : valueTlvInteger(spec.pkiStatus);
    Bytes attr = buildAttribute(oid::SCEP_PKI_STATUS, valueTlv);
    attributes.writeRaw(ByteView(attr));
  }
  if (spec.includeFailInfo) {
    Bytes valueTlv = spec.numericTextEncoded
                         ? valueTlvString(0x13, std::to_string(spec.failInfo))
                         : valueTlvInteger(spec.failInfo);
    Bytes attr = buildAttribute(oid::SCEP_FAIL_INFO, valueTlv);
    attributes.writeRaw(ByteView(attr));
  }

  if (!spec.senderNonce.empty()) {
    Bytes attr = buildAttribute(oid::SCEP_SENDER_NONCE,
                                valueTlvOctet(spec.senderNonce));
    attributes.writeRaw(ByteView(attr));
  }
  if (spec.includeRecipientNonce) {
    Bytes attr = buildAttribute(oid::SCEP_RECIPIENT_NONCE,
                                valueTlvOctet(spec.recipientNonce));
    attributes.writeRaw(ByteView(attr));
  }

  DerWriter signedSetWriter;
  signedSetWriter.writeSet([&](DerWriter& set) {
    set.writeRaw(attributes.view());
  });
  Bytes signedAttrsSetDer = signedSetWriter.take();

  Bytes outerSignature = spec.signerKey->sign(ByteView(signedAttrsSetDer));
  if (spec.corruptOuterSignature && !outerSignature.empty())
    outerSignature[4] ^= 0xFF;  // flip a digest byte inside the test signature

  Bytes sidKeyId = spec.sidKeyId;
  if (spec.sidKind == 1 && sidKeyId.empty() && spec.signerKey)
    {
      Bytes keyDigest = sha256(ByteView(spec.signerKey->spkiDer));
      sidKeyId.assign(keyDigest.begin(), keyDigest.begin() + 20);
    }

  DerWriter signerInfo;
  signerInfo.writeSequence([&](DerWriter& si) {
    si.writeInteger(spec.sidKind == 1 ? 3 : 1);
    if (spec.sidKind == 1) {
      si.writeTlv(0x80, ByteView(sidKeyId));
    } else {
      Bytes issuerNameDer = buildNameDer(spec.sidIssuer);
      Bytes serialBytes;
      for (int i = 7; i >= 0; --i)
        serialBytes.push_back(
            static_cast<std::uint8_t>((spec.sidSerial >> (8 * i)) & 0xFF));
      si.writeSequence([&](DerWriter& sid) {
        sid.writeRaw(ByteView(issuerNameDer));
        sid.writeUnsignedInteger(ByteView(serialBytes));
      });
    }
    writeAlgorithmIdentifier(si, spec.digestOid, false);
    si.writeTlv(0xA0, attributes.view());
    writeAlgorithmIdentifier(si, spec.signatureOid);
    si.writeOctetString(ByteView(outerSignature));
  });
  Bytes signerInfoDer = signerInfo.take();

  Bytes certificateBag;
  if (spec.certificateBag) {
    for (const Bytes& certificateDer : *spec.certificateBag)
      certificateBag = certificateBag + certificateDer;
  }

  DerWriter signedData;
  signedData.writeSequence([&](DerWriter& sd) {
    sd.writeInteger(1);
    sd.writeSet([&](DerWriter& digestAlgs) {
      digestAlgs.writeSequence([&](DerWriter& alg) {
        alg.writeOid(spec.digestOid);
      });
    });
    sd.writeSequence([&](DerWriter& encap) {
      encap.writeOid(oid::CMS_DATA);
      if (spec.includeEContent) {
        encap.writeExplicit(0, [&](DerWriter& content) {
          content.writeOctetString(ByteView(spec.eContent));
        });
      }
    });
    if (!certificateBag.empty()) sd.writeTlv(0xA0, ByteView(certificateBag));
    sd.writeSet([&](DerWriter& signerInfos) {
      signerInfos.writeRaw(ByteView(signerInfoDer));
    });
  });
  Bytes signedDataDer = signedData.take();

  DerWriter contentInfo;
  contentInfo.writeSequence([&](DerWriter& ci) {
    ci.writeOid(oid::CMS_SIGNED_DATA);
    ci.writeExplicit(0, [&](DerWriter& content) {
      content.writeRaw(ByteView(signedDataDer));
    });
  });
  return contentInfo.take();
}

// Builds a standard valid PKCSReq for a freshly generated CSR key.
struct FirstEnrollmentFixture {
  TestCrypto crypto;
  TestKey key;
  NonceSeq nonces;
  NameSpec subject;
  std::vector<SanSpec> sans;
  std::string password = "one-time-enrollment-secret";
  Bytes csrDer;
  std::string transactionIdHex;
  Bytes requestDer;
  Bytes senderNonce;

  explicit FirstEnrollmentFixture(std::uint64_t keySeed = 11,
                                  std::string cn = "router-edge-01")
      : key(crypto.makeKey(keySeed)),
        subject(nameWithCn(cn)),
        sans{SanSpec::dns(cn + ".example.net"),
             SanSpec::ipv4(10, 20, 30, 40)} {
    transactionIdHex = sha256Hex(ByteView(key.spkiDer));
    csrDer = buildCsrDer(key, subject, sans, password);
    senderNonce = nonces.next();
    PkiMessageSpec spec;
    spec.messageType = static_cast<int>(MessageType::PKCSReq);
    spec.transactionId = Bytes(transactionIdHex.begin(),
                              transactionIdHex.end());
    spec.senderNonce = senderNonce;
    spec.eContent = csrDer;
    spec.signerKey = &key;
    requestDer = buildPkiMessageDer(spec);
  }

  Bytes rebuildRequest(const Bytes& senderNonceOverride,
                       const std::string& passwordOverride,
                       const TestKey* signerOverride = nullptr,
                       const Bytes& txOverride = {}) {
    Bytes csr = buildCsrDer(key, subject, sans, passwordOverride);
    std::string tx = txOverride.empty() ? transactionIdHex
                                        : std::string(reinterpret_cast<const char*>(
                                                          txOverride.data()),
                                                      txOverride.size());
    PkiMessageSpec spec;
    spec.messageType = static_cast<int>(MessageType::PKCSReq);
    spec.transactionId = Bytes(tx.begin(), tx.end());
    spec.senderNonce = senderNonceOverride;
    spec.eContent = csr;
    spec.signerKey = signerOverride ? signerOverride : &key;
    return buildPkiMessageDer(spec);
  }
};

}  // namespace scep_test
