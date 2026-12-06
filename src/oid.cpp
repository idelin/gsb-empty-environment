#include "cmc_verify/oid.hpp"

#include "cmc_verify/der.hpp"

#include <sstream>

namespace cmc_verify {

Oid Oid::fromDotted(const std::string& dotted) {
  std::vector<std::uint32_t> arcs;
  std::size_t start = 0;
  while (start <= dotted.size()) {
    const std::size_t dot = dotted.find('.', start);
    const std::string token =
        dotted.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
    if (token.empty()) {
      throw der::DerError(CmcError::BadOid, "empty OID arc in '" + dotted + "'");
    }
    std::uint64_t value = 0;
    for (char c : token) {
      if (c < '0' || c > '9') {
        throw der::DerError(CmcError::BadOid, "non-numeric OID arc in '" + dotted + "'");
      }
      value = value * 10 + static_cast<std::uint64_t>(c - '0');
      if (value > 0xFFFFFFFFu) {
        throw der::DerError(CmcError::BadOid, "OID arc overflow in '" + dotted + "'");
      }
    }
    arcs.push_back(static_cast<std::uint32_t>(value));
    if (dot == std::string::npos) break;
    start = dot + 1;
  }
  if (arcs.size() < 2) {
    throw der::DerError(CmcError::BadOid, "OID must have at least two arcs");
  }
  return Oid(std::move(arcs));
}

Result<Oid> Oid::parseContent(ByteSpan content) {
  if (content.empty()) {
    return {Oid{}, Error{CmcError::BadOid, "empty OID content"}};
  }

  std::vector<std::uint32_t> arcs;
  const Byte first = content[0];
  if (first < 40) {
    arcs.push_back(0);
    arcs.push_back(first);
  } else if (first < 80) {
    arcs.push_back(1);
    arcs.push_back(static_cast<std::uint32_t>(first - 40));
  } else {
    arcs.push_back(2);
    arcs.push_back(static_cast<std::uint32_t>(first - 80));
  }

  std::uint32_t value = 0;
  bool have = false;
  for (std::size_t i = 1; i < content.size(); ++i) {
    const Byte b = content[i];
    if (!have && (b & 0x7F) == 0) {
      return {Oid{}, Error{CmcError::BadOid, "non-minimal OID base-128 encoding"}};
    }
    value = (value << 7) | static_cast<std::uint32_t>(b & 0x7F);
    have = true;
    if ((b & 0x80) == 0) {
      arcs.push_back(value);
      value = 0;
      have = false;
    } else if ((arcs.size() + 1) > 64) {
      return {Oid{}, Error{CmcError::BadOid, "OID has too many arcs"}};
    }
  }
  if (have) {
    return {Oid{}, Error{CmcError::BadOid, "truncated OID base-128 arc"}};
  }
  return {Oid(std::move(arcs)), Error{}};
}

std::string Oid::dotted() const {
  std::ostringstream out;
  for (std::size_t i = 0; i < arcs_.size(); ++i) {
    if (i) out << '.';
    out << arcs_[i];
  }
  return out.str();
}

Bytes Oid::encodeContent() const {
  if (arcs_.size() < 2) {
    throw der::DerError(CmcError::BadOid, "cannot encode OID with fewer than two arcs");
  }
  Bytes out;
  const std::uint32_t first = arcs_[0] * 40 + arcs_[1];
  if (first > 0xFF) {
    throw der::DerError(CmcError::BadOid, "first OID arcs overflow first octet");
  }
  out.push_back(static_cast<Byte>(first));
  for (std::size_t i = 2; i < arcs_.size(); ++i) {
    const std::uint32_t arc = arcs_[i];
    if (arc == 0) {
      out.push_back(0x00);
      continue;
    }
    Bytes stack;
    std::uint32_t v = arc;
    while (v > 0) {
      stack.push_back(static_cast<Byte>(v & 0x7F));
      v >>= 7;
    }
    for (std::size_t j = stack.size(); j > 0; --j) {
      Byte octet = stack[j - 1];
      if (j > 1) octet = static_cast<Byte>(octet | 0x80);
      out.push_back(octet);
    }
  }
  return out;
}

namespace oids {

const Oid& cmcBase() {
  static const Oid oid = Oid::fromDotted("1.3.6.1.5.5.7.7");
  return oid;
}
const Oid& transactionId() {
  static const Oid oid = Oid::fromDotted("1.3.6.1.5.5.7.7.5");
  return oid;
}
const Oid& senderNonce() {
  static const Oid oid = Oid::fromDotted("1.3.6.1.5.5.7.7.6");
  return oid;
}
const Oid& recipientNonce() {
  static const Oid oid = Oid::fromDotted("1.3.6.1.5.5.7.7.7");
  return oid;
}
const Oid& regInfo() {
  static const Oid oid = Oid::fromDotted("1.3.6.1.5.5.7.7.18");
  return oid;
}
const Oid& popLinkRandom() {
  static const Oid oid = Oid::fromDotted("1.3.6.1.5.5.7.7.22");
  return oid;
}
const Oid& popLinkWitness() {
  static const Oid oid = Oid::fromDotted("1.3.6.1.5.5.7.7.23");
  return oid;
}
const Oid& popLinkWitnessV2() {
  static const Oid oid = Oid::fromDotted("1.3.6.1.5.5.7.7.33");
  return oid;
}
const Oid& identityProofV2() {
  static const Oid oid = Oid::fromDotted("1.3.6.1.5.5.7.7.34");
  return oid;
}
const Oid& sha256() {
  static const Oid oid = Oid::fromDotted("2.16.840.1.101.3.4.2.1");
  return oid;
}
const Oid& sha1() {
  static const Oid oid = Oid::fromDotted("1.3.14.3.2.26");
  return oid;
}
const Oid& hmacSha256() {
  static const Oid oid = Oid::fromDotted("1.2.840.113549.2.9");
  return oid;
}
const Oid& hmacSha1() {
  static const Oid oid = Oid::fromDotted("1.2.840.113549.2.7");
  return oid;
}
const Oid& idCctPkIData() {
  static const Oid oid = Oid::fromDotted("1.3.6.1.5.5.7.12.2");
  return oid;
}
const Oid& idCctPkIResponse() {
  static const Oid oid = Oid::fromDotted("1.3.6.1.5.5.7.12.3");
  return oid;
}
const Oid& idSignedData() {
  static const Oid oid = Oid::fromDotted("1.2.840.113549.1.7.2");
  return oid;
}
const Oid& idData() {
  static const Oid oid = Oid::fromDotted("1.2.840.113549.1.7.1");
  return oid;
}

}  // namespace oids

}  // namespace cmc_verify
