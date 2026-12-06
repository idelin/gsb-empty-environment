#pragma once

#include "cmc_verify/cmc.hpp"
#include "cmc_verify/der.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace cmc_verify::build {

using der::Writer;

// Builds an AlgorithmIdentifier TLV. When withNullParameters is true an
// explicit NULL parameter is appended (common for hash OIDs in some encoders).
Bytes algorithmIdentifier(const Oid& algorithm, bool withNullParameters = false);

// Wraps a single control value TLV in a CMS Attribute:
// Attribute ::= SEQUENCE { type OID, values SET { valueTlv } }.
Bytes attribute(const Oid& type, ByteSpan valueTlv);

// Typed control constructors returning the complete Attribute TLV.
Bytes transactionIdControl(std::uint64_t transactionId);
Bytes nonceControl(const Oid& nonceOid, ByteSpan nonce);
Bytes opaqueControl(const Oid& type, ByteSpan valueTlv);

// Value-level constructors for the V2 control payloads (return the inner
// SEQUENCE TLV that becomes the Attribute value).
Bytes identityProofV2Value(const AlgorithmIdentifier& hashAlg,
                           const AlgorithmIdentifier& macAlg,
                           ByteSpan proof);
Bytes popLinkWitnessV2Value(const AlgorithmIdentifier& keyGenAlg,
                            const AlgorithmIdentifier& macAlg,
                            ByteSpan witness);
Bytes identityProofV2Control(const AlgorithmIdentifier& hashAlg,
                             const AlgorithmIdentifier& macAlg,
                             ByteSpan proof);
Bytes popLinkWitnessV2Control(const AlgorithmIdentifier& keyGenAlg,
                              const AlgorithmIdentifier& macAlg,
                              ByteSpan witness);

// controlSequence ::= SEQUENCE OF Attribute.
Bytes controlSequence(const std::vector<Bytes>& attributeTlvs);

// Builds a minimal but structurally valid PKCS#10 CertificationRequest DER
// embedding the given SubjectPublicKeyInfo TLV. The signature BIT STRING is
// supplied by the caller (the library does not verify CSR signatures).
Bytes buildPkcs10CertificationRequest(ByteSpan spkiTlv,
                                      const Oid& signatureAlgorithm,
                                      ByteSpan signatureValue);

// RFC 5272 tcr [0] IMPLICIT TaggedCertificationRequest element.
Bytes taggedTcrImplicit(ByteSpan certificationRequestDer);
// Explicit [0] wrapper (accepted by the parser as a lenient alternative).
Bytes taggedTcrExplicit(ByteSpan certificationRequestDer);

// reqSequence ::= SEQUENCE OF TaggedRequest.
Bytes requestSequence(const std::vector<Bytes>& requestElements);

// Full PKIData DER: SEQUENCE { controlSequence, reqSequence, certSequence }
// with an empty certSequence. `reqSequenceTlv` must be the exact TLV produced
// by requestSequence() so identityProofV2 covers the on-wire bytes.
Bytes pkiData(const std::vector<Bytes>& controlAttributes, ByteSpan reqSequenceTlv);

// Full PKIResponse DER: SEQUENCE { controlSequence, cmsSequence,
// otherMsgSequence } with empty companion sequences.
Bytes pkiResponse(const std::vector<Bytes>& controlAttributes);

// CMS ContentInfo wrapping a CMC content DER as SignedData
// (id-signedData with a minimal SignedData carrying encapContentInfo and an
// empty signerInfos). Useful for end-to-end unwrap tests and RA harnesses.
Bytes cmsSignedDataEnvelope(ByteSpan cmcContentDer, const Oid& cmcContentType);

// Bare ContentInfo { contentType, [0] EXPLICIT cmcContent }.
Bytes cmsContentInfoBare(ByteSpan cmcContentDer, const Oid& contentType);

// A simple X.500 Name containing one CN UTF8String RDN (test convenience).
Bytes simpleCnName(const std::string& commonName);

}  // namespace cmc_verify::build
