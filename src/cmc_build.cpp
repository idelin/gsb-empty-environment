#include "cmc_verify/cmc_build.hpp"

namespace cmc_verify::build {

Bytes algorithmIdentifier(const Oid& algorithm, bool withNullParameters) {
  Writer body;
  const Bytes oidContent = algorithm.encodeContent();
  body.writeTlv(der::kTagOid, ByteSpan(oidContent.data(), oidContent.size()));
  if (withNullParameters) body.writeNull();
  return body.encodeSequence(body.data());
}

Bytes attribute(const Oid& type, ByteSpan valueTlv) {
  Writer body;
  const Bytes oidContent = type.encodeContent();
  body.writeTlv(der::kTagOid, ByteSpan(oidContent.data(), oidContent.size()));
  Writer setBody;
  setBody.writeRaw(valueTlv);
  body.writeTlv(der::kTagSet, setBody.data());
  return body.encodeSequence(body.data());
}

Bytes transactionIdControl(std::uint64_t transactionId) {
  Writer value;
  value.writeInteger(transactionId);
  return attribute(oids::transactionId(), value.data());
}

Bytes nonceControl(const Oid& nonceOid, ByteSpan nonce) {
  Writer value;
  value.writeOctetString(nonce);
  return attribute(nonceOid, value.data());
}

Bytes opaqueControl(const Oid& type, ByteSpan valueTlv) {
  return attribute(type, valueTlv);
}

Bytes identityProofV2Value(const AlgorithmIdentifier& hashAlg,
                           const AlgorithmIdentifier& macAlg,
                           ByteSpan proof) {
  Writer body;
  auto encodeAlg = [](const AlgorithmIdentifier& alg) {
    Writer w;
    const Bytes oid = alg.algorithm.encodeContent();
    w.writeTlv(der::kTagOid, ByteSpan(oid.data(), oid.size()));
    if (alg.hasParameters) w.writeRaw(alg.parametersTlv);
    return w.encodeSequence(w.data());
  };
  const Bytes hashAlgTlv = encodeAlg(hashAlg);
  const Bytes macAlgTlv = encodeAlg(macAlg);
  body.writeRaw(hashAlgTlv);
  body.writeRaw(macAlgTlv);
  body.writeOctetString(proof);
  return body.encodeSequence(body.data());
}

Bytes popLinkWitnessV2Value(const AlgorithmIdentifier& keyGenAlg,
                           const AlgorithmIdentifier& macAlg,
                           ByteSpan witness) {
  Writer body;
  auto encodeAlg = [](const AlgorithmIdentifier& alg) {
    Writer w;
    const Bytes oid = alg.algorithm.encodeContent();
    w.writeTlv(der::kTagOid, ByteSpan(oid.data(), oid.size()));
    if (alg.hasParameters) w.writeRaw(alg.parametersTlv);
    return w.encodeSequence(w.data());
  };
  const Bytes keyGen = encodeAlg(keyGenAlg);
  const Bytes mac = encodeAlg(macAlg);
  body.writeRaw(keyGen);
  body.writeRaw(mac);
  body.writeOctetString(witness);
  return body.encodeSequence(body.data());
}

Bytes identityProofV2Control(const AlgorithmIdentifier& hashAlg,
                             const AlgorithmIdentifier& macAlg,
                             ByteSpan proof) {
  const Bytes value = identityProofV2Value(hashAlg, macAlg, proof);
  return attribute(oids::identityProofV2(), value);
}

Bytes popLinkWitnessV2Control(const AlgorithmIdentifier& keyGenAlg,
                              const AlgorithmIdentifier& macAlg,
                              ByteSpan witness) {
  const Bytes value = popLinkWitnessV2Value(keyGenAlg, macAlg, witness);
  return attribute(oids::popLinkWitnessV2(), value);
}

Bytes controlSequence(const std::vector<Bytes>& attributeTlvs) {
  Writer body;
  for (const Bytes& attr : attributeTlvs) body.writeRaw(attr);
  return body.encodeSequence(body.data());
}

Bytes simpleCnName(const std::string& commonName) {
  // Name ::= SEQUENCE OF RDN; RDN ::= SET OF AttributeTypeAndValue.
  const Oid cn = Oid::fromDotted("2.5.4.3");
  Writer atv;
  const Bytes oid = cn.encodeContent();
  atv.writeTlv(der::kTagOid, ByteSpan(oid.data(), oid.size()));
  atv.writeTlv(der::kTagUtf8String,
               ByteSpan(reinterpret_cast<const Byte*>(commonName.data()),
                        commonName.size()));
  const Bytes atvTlv = atv.encodeSequence(atv.data());
  Writer rdn;
  rdn.writeTlv(der::kTagSet, atvTlv);
  const Bytes rdnTlv = rdn.encodeSequence(rdn.data());
  Writer name;
  name.writeRaw(rdnTlv);
  return name.encodeSequence(name.data());
}

Bytes buildPkcs10CertificationRequest(ByteSpan spkiTlv,
                                      const Oid& signatureAlgorithm,
                                      ByteSpan signatureValue) {
  const Bytes name = simpleCnName("cmc-ra-client");

  Writer criBody;
  criBody.writeInteger(0);  // version v1
  criBody.writeRaw(name);   // subject
  criBody.writeRaw(spkiTlv);  // subjectPKInfo (complete SPKI TLV)
  criBody.writeTlv(der::kTagContext0Constructed,
                   ByteSpan{});  // attributes [0] IMPLICIT empty SET -> A0 00
  const Bytes cri = criBody.encodeSequence(criBody.data());

  const Bytes sigAlg = algorithmIdentifier(signatureAlgorithm, false);

  Writer csrBody;
  csrBody.writeRaw(cri);
  csrBody.writeRaw(sigAlg);
  Writer bitBody;
  bitBody.writeByte(0x00);
  bitBody.writeRaw(signatureValue);
  csrBody.writeTlv(der::kTagBitString, bitBody.data());
  return csrBody.encodeSequence(csrBody.data());
}

Bytes taggedTcrImplicit(ByteSpan certificationRequestDer) {
  // Replace the outer SEQUENCE tag (0x30) with context [0] constructed (0xA0)
  // while keeping the same content; re-encode the length canonically.
  der::Reader reader(certificationRequestDer);
  const der::Tlv csr = reader.readTlv();
  reader.requireEof();
  Writer out;
  out.writeTlv(der::kTagContext0Constructed, csr.content);
  return out.take();
}

Bytes taggedTcrExplicit(ByteSpan certificationRequestDer) {
  Writer out;
  out.writeTlv(der::kTagContext0Constructed, certificationRequestDer);
  return out.take();
}

Bytes requestSequence(const std::vector<Bytes>& requestElements) {
  Writer body;
  for (const Bytes& element : requestElements) body.writeRaw(element);
  return body.encodeSequence(body.data());
}

Bytes pkiData(const std::vector<Bytes>& controlAttributes, ByteSpan reqSequenceTlv) {
  const Bytes controls = controlSequence(controlAttributes);
  Writer outer;
  outer.writeRaw(controls);
  outer.writeRaw(reqSequenceTlv);
  outer.writeTlv(der::kTagSequence, ByteSpan{});  // empty certSequence
  return outer.encodeSequence(outer.data());
}

Bytes pkiResponse(const std::vector<Bytes>& controlAttributes) {
  const Bytes controls = controlSequence(controlAttributes);
  Writer outer;
  outer.writeRaw(controls);
  outer.writeTlv(der::kTagSequence, ByteSpan{});  // empty cmsSequence
  outer.writeTlv(der::kTagSequence, ByteSpan{});  // empty otherMsgSequence
  return outer.encodeSequence(outer.data());
}

Bytes cmsContentInfoBare(ByteSpan cmcContentDer, const Oid& contentType) {
  Writer outerBody;
  const Bytes oid = contentType.encodeContent();
  outerBody.writeTlv(der::kTagOid, ByteSpan(oid.data(), oid.size()));
  outerBody.writeTlv(der::kTagContext0Constructed, cmcContentDer);
  return outerBody.encodeSequence(outerBody.data());
}

Bytes cmsSignedDataEnvelope(ByteSpan cmcContentDer, const Oid& cmcContentType) {
  // encapContentInfo ::= SEQUENCE { eContentType OID, eContent [0] EXPLICIT OCTET STRING }
  Writer eContentOctets;
  eContentOctets.writeOctetString(cmcContentDer);
  Writer encapBody;
  const Bytes ctOid = cmcContentType.encodeContent();
  encapBody.writeTlv(der::kTagOid, ByteSpan(ctOid.data(), ctOid.size()));
  encapBody.writeTlv(der::kTagContext0Constructed, eContentOctets.data());
  const Bytes encapContentInfo = encapBody.encodeSequence(encapBody.data());

  // SignedData ::= SEQUENCE { version INTEGER, digestAlgorithms SET,
  //                          encapContentInfo, signerInfos SET }
  Writer signedDataBody;
  signedDataBody.writeInteger(1);
  signedDataBody.writeTlv(der::kTagSet, ByteSpan{});  // empty digestAlgorithms
  signedDataBody.writeRaw(encapContentInfo);
  signedDataBody.writeTlv(der::kTagSet, ByteSpan{});  // empty signerInfos
  const Bytes signedData = signedDataBody.encodeSequence(signedDataBody.data());

  // ContentInfo ::= SEQUENCE { contentType id-signedData, content [0] EXPLICIT SignedData }
  return cmsContentInfoBare(ByteSpan(signedData.data(), signedData.size()),
                            oids::idSignedData());
}

}  // namespace cmc_verify::build
