#include "bpsec/eid.h"

namespace bpsec {

EID EID::ipn(std::uint64_t node, std::uint64_t service) {
  EID eid;
  eid.scheme = 2;
  eid.ipnNode = node;
  eid.ipnService = service;
  return eid;
}

EID EID::dtn(std::string schemeSpecificPart) {
  EID eid;
  eid.scheme = 1;
  eid.dtnSsp = std::move(schemeSpecificPart);
  return eid;
}

EID EID::none() { return dtn("none"); }

std::string EID::toString() const {
  if (scheme == 2) {
    return "ipn:" + std::to_string(ipnNode) + "." + std::to_string(ipnService);
  }
  if (scheme == 1) {
    return "dtn:" + dtnSsp;
  }
  return "scheme-" + std::to_string(scheme) + ":" + dtnSsp;
}

Bytes EID::encodeCbor() const {
  CborValue ssp;
  if (scheme == 2) {
    ssp = CborValue::makeArray(
        {CborValue::makeUInt(ipnNode), CborValue::makeUInt(ipnService)});
  } else {
    ssp = CborValue::makeText(dtnSsp);
  }
  CborValue array = CborValue::makeArray({CborValue::makeUInt(scheme), std::move(ssp)});
  return cborEncode(array);
}

EID EID::decode(const CborValue& value) {
  const std::vector<CborValue>& parts = value.asArray();
  if (parts.size() != 2) throw CborError("EID must be a 2-element CBOR array");
  EID eid;
  eid.scheme = parts[0].asUInt();
  if (eid.scheme == 2) {
    const std::vector<CborValue>& ssp = parts[1].asArray();
    if (ssp.size() != 2) throw CborError("ipn EID SSP must be [node, service]");
    eid.ipnNode = ssp[0].asUInt();
    eid.ipnService = ssp[1].asUInt();
  } else if (eid.scheme == 1) {
    eid.dtnSsp = parts[1].asText();
  } else {
    throw CborError("Unsupported EID scheme id in BPSec engine");
  }
  return eid;
}

bool EID::operator==(const EID& other) const {
  if (scheme != other.scheme) return false;
  if (scheme == 2) return ipnNode == other.ipnNode && ipnService == other.ipnService;
  return dtnSsp == other.dtnSsp;
}

}  // namespace bpsec
