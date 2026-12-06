#pragma once

#include "cmc_verify/common.hpp"
#include "cmc_verify/oid.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace cmc_verify {

enum class CmcMessageKind { PkiData, PkiResponse };

// CMS AlgorithmIdentifier ::= SEQUENCE { algorithm OBJECT IDENTIFIER,
//                                    parameters ANY DEFINED BY algorithm OPTIONAL }
struct AlgorithmIdentifier {
  Oid algorithm;
  // Raw DER of the parameters TLV (e.g. 05 00 for NULL); empty when absent.
  Bytes parametersTlv;
  bool hasParameters = false;
};

// One CMC control, carried as a CMS Attribute inside controlSequence:
// Attribute ::= SEQUENCE { type OID, values SET SIZE(1..MAX) OF ANY }
// The library enforces exactly one value for every control it parses.
struct ControlAttribute {
  Oid type;
  Bytes valueTlv;      // Complete TLV of the single control value
  Bytes valueContent;  // Content octets of that TLV
};

// IdentityProofV2 ::= SEQUENCE {
//     hashAlgId  AlgorithmIdentifier,   -- shared-secret -> MAC key
//     macAlgId   AlgorithmIdentifier,   -- MAC over reqSequence
//     witness    OCTET STRING }
struct IdentityProofV2 {
  AlgorithmIdentifier hashAlg;
  AlgorithmIdentifier macAlg;
  Bytes proof;
};

// PopLinkWitnessV2 ::= SEQUENCE {
//     keyGenAlgorithm AlgorithmIdentifier,  -- shared-secret -> MAC key
//     macAlgorithm    AlgorithmIdentifier,  -- MAC over random + public key
//     witness         OCTET STRING }
struct PopLinkWitnessV2 {
  AlgorithmIdentifier keyGenAlg;
  AlgorithmIdentifier macAlg;
  Bytes witness;
};

// Parsed PKIData / PKIResponse. The control set is available in wire order in
// `controls` and by OID in `controlIndex`; duplicate OIDs are rejected during
// parsing so a successful parse never contains duplicates.
struct CmcMessage {
  CmcMessageKind kind = CmcMessageKind::PkiData;
  Bytes der;  // Original complete message DER

  std::vector<ControlAttribute> controls;
  std::map<Oid, std::size_t> controlIndex;

  // Exact DER TLV bytes of the PKIData.reqSequence field, including the
  // SEQUENCE tag and length, as required by RFC 5272 identityProofV2.
  Bytes reqSequenceTlv;

  // Complete SubjectPublicKeyInfo TLVs extracted from the certification
  // requests inside reqSequence (PKCS#10 TaggedCertificationRequest and, on a
  // best-effort basis, CRMF CertReqMsg).
  std::vector<Bytes> spkiTlvs;

  // Convenience views of the pinned controls.
  bool hasTransactionId = false;
  std::uint64_t transactionId = 0;
  Bytes transactionIdContent;  // Canonical INTEGER content bytes (replay key)

  bool hasSenderNonce = false;
  Bytes senderNonce;

  bool hasRecipientNonce = false;
  Bytes recipientNonce;

  bool hasPopLinkRandom = false;
  Bytes popLinkRandom;

  bool hasIdentityProofV2 = false;
  IdentityProofV2 identityProof;

  bool hasPopLinkWitnessV2 = false;
  PopLinkWitnessV2 popLinkWitness;

  bool hasRegInfo = false;
  Bytes regInfoValue;

  const ControlAttribute* findControl(const Oid& oid) const;
};

// Parses a PKIData DER value (the CMC Full PKI Request content).
Result<CmcMessage> parsePkiData(ByteSpan der);

// Parses a PKIResponse DER value (the CMC response content).
Result<CmcMessage> parsePkiResponse(ByteSpan der);

// Generic entry point selecting the expected outer structure.
Result<CmcMessage> parseCmcMessage(ByteSpan der, CmcMessageKind kind);

// Unwraps a CMS ContentInfo (optionally containing SignedData /
// EnvelopedData-independent encapContentInfo) and returns the encapsulated CMC
// content DER (PKIData or PKIResponse). Accepts both the full CMS SignedData
// envelope and a bare id-cct-PKIData/id-cct-PKIResponse ContentInfo.
Result<Bytes> extractCmcContent(ByteSpan cmsDer);

// Extracts the SubjectPublicKeyInfo TLV from a PKCS#10 CertificationRequest
// DER (the complete outer SEQUENCE TLV). Returns an error when the structure
// does not match.
Result<Bytes> extractPkcs10Spki(ByteSpan certificationRequestDer);

// Human-readable dump used by the CLI and diagnostics.
std::string describeMessage(const CmcMessage& message);

}  // namespace cmc_verify
