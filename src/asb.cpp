#include "bpsec/asb.h"

#include <stdexcept>
#include <utility>

namespace bpsec {

std::uint64_t SecurityParameter::uintValue() const { return value.asUInt(); }

const Bytes& SecurityParameter::bytesValue() const { return value.asBytes(); }

const SecurityParameter* Asb::findParameter(std::uint64_t type) const {
  for (const SecurityParameter& param : parameters)
    if (param.type == type) return &param;
  return nullptr;
}

std::uint64_t Asb::uintParameter(std::uint64_t type, std::uint64_t defaultValue) const {
  const SecurityParameter* param = findParameter(type);
  if (param == nullptr) return defaultValue;
  return param->uintValue();
}

Bytes Asb::bytesParameter(std::uint64_t type) const {
  const SecurityParameter* param = findParameter(type);
  if (param == nullptr) return {};
  return param->bytesValue();
}

const std::vector<SecurityResult>* Asb::resultSetFor(std::size_t targetIndex) const {
  if (targetIndex >= resultSets.size()) return nullptr;
  return &resultSets[targetIndex];
}

const SecurityResult* Asb::findResult(const std::vector<SecurityResult>& set,
                                      std::uint64_t type) {
  for (const SecurityResult& result : set)
    if (result.type == type) return &result;
  return nullptr;
}

Bytes Asb::tagForTarget(std::size_t targetIndex) const {
  const std::vector<SecurityResult>* set = resultSetFor(targetIndex);
  if (set == nullptr) return {};
  const SecurityResult* result = findResult(*set, kSecResultTag);
  return result == nullptr ? Bytes{} : result->value;
}

void Asb::setSingleTag(Bytes tag) {
  resultSets.clear();
  std::vector<SecurityResult> set;
  set.push_back(SecurityResult{kSecResultTag, std::move(tag)});
  resultSets.push_back(std::move(set));
}

Bytes Asb::encode() const {
  CborValue targets = CborValue::makeArray({});
  for (std::uint64_t target : this->targets)
    targets.arrayValue.push_back(CborValue::makeUInt(target));

  CborValue sourceValue = cborDecode(ByteView(source.encodeCbor()), true);

  CborValue params = CborValue::makeArray({});
  for (const SecurityParameter& param : parameters) {
    params.arrayValue.push_back(CborValue::makeArray(
        {CborValue::makeUInt(param.type), param.value}));
  }

  CborValue results = CborValue::makeArray({});
  for (const std::vector<SecurityResult>& targetSet : resultSets) {
    CborValue setArray = CborValue::makeArray({});
    for (const SecurityResult& result : targetSet) {
      setArray.arrayValue.push_back(CborValue::makeArray(
          {CborValue::makeUInt(result.type), CborValue::makeBytes(result.value)}));
    }
    results.arrayValue.push_back(std::move(setArray));
  }

  CborValue asb = CborValue::makeArray({
      std::move(targets),
      CborValue::makeUInt(contextId),
      CborValue::makeUInt(flags),
      std::move(sourceValue),
      std::move(params),
      std::move(results),
  });
  return cborEncode(asb);
}

Asb Asb::decode(const CborValue& value) {
  const std::vector<CborValue>& top = value.asArray();
  if (top.size() != 6) throw CborError("ASB must be a 6-element CBOR array");

  Asb asb;
  for (const CborValue& target : top[0].asArray()) asb.targets.push_back(target.asUInt());
  asb.contextId = top[1].asUInt();
  asb.flags = top[2].asUInt();
  asb.source = EID::decode(top[3]);

  for (const CborValue& item : top[4].asArray()) {
    const std::vector<CborValue>& pair = item.asArray();
    if (pair.size() != 2) throw CborError("Security parameter must be a [type, value] pair");
    SecurityParameter param;
    param.type = pair[0].asUInt();
    param.value = pair[1];
    asb.parameters.push_back(std::move(param));
  }

  for (const CborValue& targetEntry : top[5].asArray()) {
    std::vector<SecurityResult> targetSet;
    for (const CborValue& item : targetEntry.asArray()) {
      const std::vector<CborValue>& pair = item.asArray();
      if (pair.size() != 2)
        throw CborError("Security result must be a [result-id, result-value] pair");
      SecurityResult result;
      result.type = pair[0].asUInt();
      result.value = pair[1].asBytes();
      targetSet.push_back(std::move(result));
    }
    asb.resultSets.push_back(std::move(targetSet));
  }
  return asb;
}

Asb Asb::bibHmac(const std::vector<std::uint64_t>& targets, const EID& source,
                 std::uint64_t scopeFlags, std::uint64_t shaVariant) {
  Asb asb;
  asb.targets = targets;
  asb.contextId = kCtxBibHmacSha256;
  asb.flags = kAsbFlagContextParametersPresent;
  asb.source = source;
  asb.parameters.push_back(
      {kBibParamShaVariant, CborValue::makeUInt(shaVariant)});
  asb.parameters.push_back(
      {kBibParamIntegrityScopeFlags, CborValue::makeUInt(scopeFlags)});
  return asb;
}

Asb Asb::bcbAesGcm(const std::vector<std::uint64_t>& targets, const EID& source,
                   const Bytes& iv, std::uint64_t aesVariant, std::uint64_t aadScope) {
  Asb asb;
  asb.targets = targets;
  asb.contextId = kCtxBcbAesGcm;
  asb.flags = kAsbFlagContextParametersPresent;
  asb.source = source;
  asb.parameters.push_back({kCbcParamIv, CborValue::makeBytes(iv)});
  asb.parameters.push_back(
      {kCbcParamAesVariant, CborValue::makeUInt(aesVariant)});
  asb.parameters.push_back(
      {kCbcParamAadScopeFlags, CborValue::makeUInt(aadScope)});
  return asb;
}

Asb parseAsb(ByteView blockData) { return Asb::decode(cborDecode(blockData, true)); }

}  // namespace bpsec
