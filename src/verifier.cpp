#include "cv2x/verifier.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <unordered_set>
#include <utility>

namespace {

using namespace cv2x;

std::size_t coordinateOctets(Curve curve) {
    switch (curve) {
    case Curve::NistP256:
    case Curve::BrainpoolP256r1:
        return 32;
    case Curve::NistP384:
    case Curve::BrainpoolP384r1:
        return 48;
    }
    return 0;
}

bool isNist(Curve curve) {
    return curve == Curve::NistP256 || curve == Curve::NistP384;
}

void fail(VerificationResult& result, ErrorCode code, const std::string& message) {
    result.failures.push_back(Diagnostic{code, 0, message});
}

std::optional<Bytes> checkedSha256(const Sha256Fn& sha, const Bytes& data,
                                   VerificationResult& result) {
    if (!sha) {
        fail(result, ErrorCode::CryptoUnavailable,
             "SHA-256 callback is not configured");
        return std::nullopt;
    }
    Bytes digest = sha(data);
    if (digest.size() != 32) {
        fail(result, ErrorCode::CryptoUnavailable,
             "SHA-256 callback must return 32 octets");
        return std::nullopt;
    }
    return digest;
}

bool bitmapRangeCovers(const BitmapSspRange& parent,
                       const BitmapSspRange& child) {
    const std::size_t bytes =
        std::max({parent.sspBitmask.size(), child.sspBitmask.size(),
                  parent.sspValue.size(), child.sspValue.size(), size_t{1}});
    for (std::size_t i = 0; i < bytes; ++i) {
        const std::uint8_t parentMask =
            i < parent.sspBitmask.size() ? parent.sspBitmask[i] : 0;
        const std::uint8_t parentValue =
            i < parent.sspValue.size() ? parent.sspValue[i] : 0;
        const std::uint8_t childMask =
            i < child.sspBitmask.size() ? child.sspBitmask[i] : 0;
        const std::uint8_t childValue =
            i < child.sspValue.size() ? child.sspValue[i] : 0;

        // Every bit constrained by the parent must also be constrained by the
        // child, and to the same value.  Otherwise the child can issue a value
        // outside the parent's permitted set.
        if ((parentMask & static_cast<std::uint8_t>(~childMask)) != 0) {
            return false;
        }
        if (((childValue ^ parentValue) & parentMask) != 0) {
            return false;
        }
    }
    return true;
}

bool sspValueMatchesBitmapRange(const BitmapSspRange& range,
                                const Bytes& bitmap) {
    const std::size_t bytes = std::max(
        range.sspBitmask.size(),
        std::max(range.sspValue.size(), bitmap.size()));
    for (std::size_t i = 0; i < bytes; ++i) {
        const std::uint8_t mask =
            i < range.sspBitmask.size() ? range.sspBitmask[i] : 0;
        const std::uint8_t value =
            i < range.sspValue.size() ? range.sspValue[i] : 0;
        const std::uint8_t b = i < bitmap.size() ? bitmap[i] : 0;
        if (((b ^ value) & mask) != 0) {
            return false;
        }
    }
    return true;
}

bool sspRangeCoversSsp(const std::optional<SspRange>& range,
                       const std::optional<ServiceSpecificPermissions>& child) {
    if (!range.has_value()) {
        return !child.has_value();
    }

    const SspRange& r = *range;
    if (r.kind == SspRange::Kind::All) {
        return true;
    }
    if (!child.has_value()) {
        return false;
    }
    if (r.kind == SspRange::Kind::Opaque) {
        return child->kind == ServiceSpecificPermissions::Kind::Opaque &&
               std::find(r.opaqueValues.begin(), r.opaqueValues.end(),
                         child->opaqueValue) != r.opaqueValues.end();
    }
    return child->kind == ServiceSpecificPermissions::Kind::Bitmap &&
           sspValueMatchesBitmapRange(r.bitmapRange, child->bitmap);
}

bool sspRangeCoversRange(const std::optional<SspRange>& parent,
                         const std::optional<SspRange>& child) {
    if (!parent.has_value()) {
        return !child.has_value();
    }
    if (parent->kind == SspRange::Kind::All) {
        return true;
    }
    if (!child.has_value()) {
        return false;
    }
    if (child->kind == SspRange::Kind::All) {
        return false;
    }
    if (parent->kind == SspRange::Kind::Opaque) {
        if (child->kind != SspRange::Kind::Opaque) {
            return false;
        }
        for (const auto& value : child->opaqueValues) {
            if (std::find(parent->opaqueValues.begin(),
                          parent->opaqueValues.end(),
                          value) == parent->opaqueValues.end()) {
                return false;
            }
        }
        return true;
    }
    if (child->kind != SspRange::Kind::BitmapRange) {
        return false;
    }
    return bitmapRangeCovers(parent->bitmapRange, child->bitmapRange);
}

bool subjectCoversPsidSsp(const SubjectPermissions& subject,
                          const PsidSsp& entry) {
    if (subject.all) {
        return true;
    }
    const auto it = std::find_if(
        subject.explicitRanges.begin(), subject.explicitRanges.end(),
        [&](const PsidSspRange& range) { return range.psid == entry.psid; });
    if (it == subject.explicitRanges.end()) {
        return false;
    }
    return sspRangeCoversSsp(it->sspRange, entry.ssp);
}

bool subjectCoversSubject(const SubjectPermissions& parent,
                          const SubjectPermissions& child) {
    if (parent.all) {
        return true;
    }
    if (child.all) {
        return false;
    }
    for (const auto& childRange : child.explicitRanges) {
        const auto it = std::find_if(
            parent.explicitRanges.begin(), parent.explicitRanges.end(),
            [&](const PsidSspRange& range) {
                return range.psid == childRange.psid;
            });
        if (it == parent.explicitRanges.end()) {
            return false;
        }
        if (!sspRangeCoversRange(it->sspRange, childRange.sspRange)) {
            return false;
        }
    }
    return true;
}

bool groupCoversAppPermissions(
    const PsidGroupPermissions& group,
    const std::optional<std::vector<PsidSsp>>& appPermissions) {
    if (!appPermissions.has_value()) {
        return true;
    }
    for (const auto& entry : *appPermissions) {
        if (!subjectCoversPsidSsp(group.subjectPermissions, entry)) {
            return false;
        }
    }
    return true;
}

bool groupCoversIssuePermissions(
    const PsidGroupPermissions& group,
    const std::optional<std::vector<PsidGroupPermissions>>& issuePermissions) {
    if (!issuePermissions.has_value()) {
        return true;
    }
    for (const auto& childGroup : *issuePermissions) {
        if (!subjectCoversSubject(group.subjectPermissions,
                                  childGroup.subjectPermissions)) {
            return false;
        }
    }
    return true;
}

bool depthAllowed(const PsidGroupPermissions& group, std::size_t depth) {
    const std::uint64_t min = group.minChainLength;
    const std::uint64_t max =
        static_cast<std::uint64_t>(group.minChainLength) +
        static_cast<std::uint64_t>(group.chainLengthRange);
    return static_cast<std::uint64_t>(depth) >= min &&
           static_cast<std::uint64_t>(depth) <= max;
}

void checkIssuance(const Certificate& parent, const Certificate& child,
                   std::size_t depthBelow, VerificationResult& result) {
    if (!parent.toBeSigned.certIssuePermissions.has_value()) {
        fail(result, ErrorCode::IssuanceNotPermitted,
             "issuing certificate has no certIssuePermissions");
        return;
    }

    bool coveredButWrongDepth = false;
    for (const auto& group : *parent.toBeSigned.certIssuePermissions) {
        const bool covers =
            groupCoversAppPermissions(group, child.toBeSigned.appPermissions) &&
            groupCoversIssuePermissions(group,
                                        child.toBeSigned.certIssuePermissions);
        if (!covers) {
            continue;
        }
        if (depthAllowed(group, depthBelow)) {
            return;
        }
        coveredButWrongDepth = true;
    }

    if (coveredButWrongDepth) {
        fail(result, ErrorCode::ChainLengthNotPermitted,
             "certificate chain depth is outside certIssuePermissions");
    } else {
        fail(result, ErrorCode::IssuanceNotPermitted,
             "issuing certificate permissions do not cover the child");
    }
}

void checkValiditySubset(const Certificate& parent, const Certificate& child,
                         VerificationResult& result) {
    const std::uint64_t parentStart =
        parent.toBeSigned.validityPeriod.startMicroseconds();
    const std::uint64_t parentEnd =
        parent.toBeSigned.validityPeriod.endMicroseconds();
    const std::uint64_t childStart =
        child.toBeSigned.validityPeriod.startMicroseconds();
    const std::uint64_t childEnd =
        child.toBeSigned.validityPeriod.endMicroseconds();

    if (childStart < parentStart || childEnd > parentEnd) {
        fail(result, ErrorCode::ValidityNotContained,
             "child validityPeriod is not a subset of issuer validityPeriod");
    }
}

void checkRegionSubset(const Certificate& parent, const Certificate& child,
                       VerificationResult& result) {
    const auto& parentRegion = parent.toBeSigned.region;
    const auto& childRegion = child.toBeSigned.region;

    if (!parentRegion.has_value()) {
        return; // unrestricted issuer
    }
    if (!childRegion.has_value()) {
        fail(result, ErrorCode::RegionNotContained,
             "child has no region although issuer is geographically bounded");
        return;
    }
    const ContainmentResult containment =
        parentRegion->containsRegion(*childRegion);
    if (!containment.contained) {
        fail(result, ErrorCode::RegionNotContained,
             containment.reason.empty()
                 ? "child region is outside issuer region"
                 : containment.reason);
    }
}

void checkCertificateTime(const Certificate& cert, std::uint64_t now,
                          VerificationResult& result) {
    const std::uint64_t start = cert.toBeSigned.validityPeriod.startMicroseconds();
    const std::uint64_t end = cert.toBeSigned.validityPeriod.endMicroseconds();
    if (now < start) {
        fail(result, ErrorCode::CertificateNotYetValid,
             "certificate validityPeriod has not started");
    } else if (now >= end) {
        fail(result, ErrorCode::CertificateExpired,
             "certificate validityPeriod has ended");
    }
}

bool keyCanVerify(const PublicVerificationKey& key,
                  const EcdsaSignature& signature) {
    if (!isNist(key.curve) || key.curve != signature.curve) {
        return false;
    }
    const std::size_t size = coordinateOctets(key.curve);
    if (size == 0 || signature.s.size() != size ||
        signature.r.x.size() != size) {
        return false;
    }
    if (key.point.form == PointForm::XOnly ||
        key.point.form == PointForm::Fill ||
        key.point.x.size() != size) {
        return false;
    }
    if (key.point.form == PointForm::Uncompressed &&
        key.point.y.size() != size) {
        return false;
    }
    return true;
}

bool verifyEcdsa(const CryptoProvider& crypto,
                 const PublicVerificationKey& key,
                 const Signature& signature,
                 const Bytes& digest,
                 VerificationResult& result) {
    if (!crypto.verifyEcdsa) {
        fail(result, ErrorCode::CryptoUnavailable,
             "ECDSA verification callback is not configured");
        return false;
    }
    if (!keyCanVerify(key, signature.ecdsa)) {
        fail(result, ErrorCode::InvalidSignature,
             "signature algorithm does not match the verification key");
        return false;
    }
    if (!crypto.verifyEcdsa(key, digest, signature.ecdsa)) {
        fail(result, ErrorCode::InvalidSignature,
             "ECDSA signature verification failed");
        return false;
    }
    return true;
}

std::optional<Bytes> signatureDigest(const CryptoProvider& crypto,
                                     const Bytes& tbs,
                                     const Bytes& signerCertificate,
                                     VerificationResult& result) {
    auto tbsHash = checkedSha256(crypto.sha256, tbs, result);
    if (!tbsHash.has_value()) {
        return std::nullopt;
    }
    auto certHash = checkedSha256(crypto.sha256, signerCertificate, result);
    if (!certHash.has_value()) {
        return std::nullopt;
    }
    Bytes joined;
    joined.reserve(tbsHash->size() + certHash->size());
    joined.insert(joined.end(), tbsHash->begin(), tbsHash->end());
    joined.insert(joined.end(), certHash->begin(), certHash->end());
    return checkedSha256(crypto.sha256, joined, result);
}

struct ChainView {
    std::vector<const Certificate*> certificates;
    std::vector<HashedId8> ids;
    // Embedded signer certificates must outlive the pointers in `certificates`.
    std::vector<Certificate> ownedCertificates;
};

bool buildChain(const SignedData& data, const VerificationOptions& options,
                const CryptoProvider& crypto, ChainView& chain,
                VerificationResult& result) {
    if (!options.store) {
        fail(result, ErrorCode::UntrustedRoot,
             "no certificate store / trust anchors configured");
        return false;
    }
    if (!options.store->hasSha256()) {
        fail(result, ErrorCode::CryptoUnavailable,
             "certificate store has no SHA-256 callback");
        return false;
    }

    if (data.signer.kind == SignerIdentifier::Kind::Certificate) {
        chain.ownedCertificates = data.signer.certificates;
    } else if (data.signer.kind == SignerIdentifier::Kind::Self) {
        fail(result, ErrorCode::UnknownSignerCertificate,
             "SignerIdentifier self cannot be used for a signed message");
        return false;
    }

    std::unordered_map<HashedId8, const Certificate*> embeddedById;
    for (const auto& cert : chain.ownedCertificates) {
        auto id = computeHashedId8(cert, crypto.sha256);
        if (!id.ok()) {
            fail(result, id.error.code, id.error.message);
            return false;
        }
        embeddedById.emplace(*id.value, &cert);
    }

    const Certificate* leaf = nullptr;
    if (data.signer.kind == SignerIdentifier::Kind::Digest) {
        leaf = options.store->find(data.signer.digest);
        if (!leaf) {
            fail(result, ErrorCode::UnknownSignerCertificate,
                 "signer digest does not resolve to a loaded certificate");
            return false;
        }
    } else {
        if (chain.ownedCertificates.empty()) {
            fail(result, ErrorCode::UnknownSignerCertificate,
                 "empty signer certificate sequence");
            return false;
        }
        leaf = &chain.ownedCertificates.front();
    }

    auto lookup = [&](const HashedId8& id) -> const Certificate* {
        if (const Certificate* c = options.store->find(id)) {
            return c;
        }
        const auto it = embeddedById.find(id);
        return it == embeddedById.end() ? nullptr : it->second;
    };

    std::unordered_set<HashedId8> visited;
    const Certificate* current = leaf;

    while (true) {
        auto currentId = computeHashedId8(*current, crypto.sha256);
        if (!currentId.ok()) {
            fail(result, currentId.error.code, currentId.error.message);
            return false;
        }
        if (!visited.insert(*currentId.value).second) {
            fail(result, ErrorCode::ChainCycle, "certificate chain contains a cycle");
            return false;
        }

        chain.certificates.push_back(current);
        chain.ids.push_back(*currentId.value);

        if (options.store->isTrusted(*currentId.value)) {
            return true;
        }
        if (chain.certificates.size() >= options.maxChainLength) {
            fail(result, ErrorCode::ChainTooLong,
                 "certificate chain exceeds configured maximum length");
            return false;
        }

        const IssuerIdentifier& issuer = current->issuer;
        if (issuer.kind == IssuerIdentifier::Kind::Self) {
            fail(result, ErrorCode::UntrustedRoot,
                 "self-issued certificate is not a configured trust anchor");
            return false;
        }
        if (issuer.kind != IssuerIdentifier::Kind::Sha256AndDigest) {
            fail(result, ErrorCode::UnsupportedFeature,
                 "only SHA-256 issuer identifiers are supported");
            return false;
        }

        const Certificate* parent = lookup(issuer.sha256Digest);
        if (!parent) {
            fail(result, ErrorCode::BrokenChain,
                 "issuer certificate is not loaded");
            return false;
        }

        auto parentId = computeHashedId8(*parent, crypto.sha256);
        if (!parentId.ok()) {
            fail(result, parentId.error.code, parentId.error.message);
            return false;
        }
        if (*parentId.value != issuer.sha256Digest) {
            fail(result, ErrorCode::BrokenChain,
                 "issuer HashedId8 does not match parent certificate");
            return false;
        }

        current = parent;
    }
}

bool isMessageTimeInValidity(const Certificate& leaf, std::uint64_t generation,
                             VerificationResult& result) {
    const std::uint64_t start =
        leaf.toBeSigned.validityPeriod.startMicroseconds();
    const std::uint64_t end = leaf.toBeSigned.validityPeriod.endMicroseconds();
    if (generation < start || generation >= end) {
        fail(result, ErrorCode::MessageTimeOutOfRange,
             "HeaderInfo.generationTime is outside the leaf validityPeriod");
        return false;
    }
    return true;
}

} // namespace

namespace cv2x {

Result<HashedId8> computeHashedId8(const Certificate& certificate,
                                   const Sha256Fn& sha256) {
    if (!sha256) {
        return Result<HashedId8>{
            std::nullopt,
            Diagnostic{ErrorCode::CryptoUnavailable, 0,
                       "SHA-256 callback is not configured"}};
    }
    if (certificate.encoded.empty()) {
        return Result<HashedId8>{
            std::nullopt,
            Diagnostic{ErrorCode::InvalidValue, 0,
                       "certificate has no encoded bytes"}};
    }
    Bytes digest = sha256(certificate.encoded);
    if (digest.size() != 32) {
        return Result<HashedId8>{
            std::nullopt,
            Diagnostic{ErrorCode::CryptoUnavailable, 0,
                       "SHA-256 callback must return 32 octets"}};
    }
    HashedId8 id;
    for (std::size_t i = 0; i < 8; ++i) {
        id.bytes[i] = digest[digest.size() - 8 + i];
    }
    return Result<HashedId8>{id, Diagnostic{}};
}

CertificateStore::CertificateStore(Sha256Fn sha256)
    : sha256_(std::move(sha256)) {}

bool CertificateStore::add(const Certificate& certificate,
                           Diagnostic* error) {
    auto id = computeHashedId8(certificate, sha256_);
    if (!id.ok()) {
        if (error) {
            *error = id.error;
        }
        return false;
    }
    certificates_[*id.value] = certificate;
    return true;
}

bool CertificateStore::addTrustedRoot(const Certificate& certificate,
                                      Diagnostic* error) {
    if (!add(certificate, error)) {
        return false;
    }
    auto id = computeHashedId8(certificate, sha256_);
    trustedRoots_.insert(*id.value);
    return true;
}

void CertificateStore::addTrustedRoot(const HashedId8& id) {
    trustedRoots_.insert(id);
}

bool CertificateStore::contains(const HashedId8& id) const {
    return certificates_.count(id) != 0;
}

bool CertificateStore::isTrusted(const HashedId8& id) const {
    return trustedRoots_.count(id) != 0;
}

const Certificate* CertificateStore::find(const HashedId8& id) const {
    const auto it = certificates_.find(id);
    return it == certificates_.end() ? nullptr : &it->second;
}

bool RevocationList::revoke(const Certificate& certificate,
                            const Sha256Fn& sha256, Diagnostic* error) {
    auto id = computeHashedId8(certificate, sha256);
    if (!id.ok()) {
        if (error) {
            *error = id.error;
        }
        return false;
    }
    revoked_.insert(*id.value);
    return true;
}

bool VerificationResult::has(ErrorCode code) const noexcept {
    for (const auto& f : failures) {
        if (f.code == code) {
            return true;
        }
    }
    return false;
}

Verifier::Verifier(CryptoProvider crypto) : crypto_(std::move(crypto)) {}

VerificationResult Verifier::verify(const Ieee1609Dot2Data& data,
                                    const VerificationOptions& options) const {
    VerificationResult result;
    if (data.contentType != 1 || !data.signedData) {
        fail(result, ErrorCode::UnsupportedFeature,
             "Ieee1609Dot2Data does not contain signedData");
        return result;
    }
    return verify(*data.signedData, options);
}

VerificationResult Verifier::verify(const SignedData& data,
                                    const VerificationOptions& options) const {
    VerificationResult result;

    if (!crypto_.usable()) {
        fail(result, ErrorCode::CryptoUnavailable,
             "SHA-256 and ECDSA callbacks are required");
        return result;
    }
    if (data.hashId != 0) {
        fail(result, ErrorCode::HashAlgorithmUnsupported,
             "SignedData hashId must be SHA-256 (0)");
        return result;
    }

    ChainView chain;
    if (!buildChain(data, options, crypto_, chain, result)) {
        return result;
    }
    result.chain = chain.ids;

    if (chain.certificates.empty()) {
        fail(result, ErrorCode::BrokenChain, "empty certificate chain");
        return result;
    }

    const Certificate& leaf = *chain.certificates.front();

    // Every certificate in the chain must be unrevoked and currently valid.
    for (const auto& id : chain.ids) {
        if (options.revocation && options.revocation->isRevoked(id)) {
            fail(result, ErrorCode::CertificateRevoked,
                 "a certificate in the chain is revoked");
        }
    }
    for (const Certificate* cert : chain.certificates) {
        checkCertificateTime(*cert, options.nowMicroseconds, result);
    }

    // Chain policy: every parent/child edge must satisfy validity, geography,
    // issuance permissions and permitted chain depth.
    for (std::size_t i = 0; i + 1 < chain.certificates.size(); ++i) {
        const Certificate& child = *chain.certificates[i];
        const Certificate& parent = *chain.certificates[i + 1];
        checkValiditySubset(parent, child, result);
        checkRegionSubset(parent, child, result);
        checkIssuance(parent, child, i + 1, result);
    }

    // Resolve the leaf public key and verify signatures from the root down.
    PublicVerificationKey currentKey;
    const Certificate& root = *chain.certificates.back();
    if (!root.toBeSigned.verifyKeyIndicator.isVerificationKey) {
        fail(result, ErrorCode::ImplicitReconstructionFailed,
             "implicit trust anchors are not supported");
        return result;
    }
    currentKey = root.toBeSigned.verifyKeyIndicator.verificationKey;

    if (options.verifyRootSelfSignature &&
        root.issuer.kind == IssuerIdentifier::Kind::Self) {
        if (!root.signature.has_value()) {
            fail(result, ErrorCode::MissingSignature,
                 "trust anchor has no self-signature");
        } else {
            auto digest = signatureDigest(crypto_, root.tbsEncoded,
                                          root.encoded, result);
            if (digest.has_value()) {
                (void)verifyEcdsa(crypto_, currentKey, *root.signature,
                                  *digest, result);
            }
        }
    }

    for (std::size_t i = chain.certificates.size() - 1; i > 0; --i) {
        const Certificate& child = *chain.certificates[i - 1];
        const Certificate& parent = *chain.certificates[i];
        (void)parent;

        if (child.type == Certificate::Type::Explicit) {
            if (!child.signature.has_value()) {
                fail(result, ErrorCode::MissingSignature,
                     "explicit child certificate has no signature");
                return result;
            }
            auto digest = signatureDigest(crypto_, child.tbsEncoded,
                                          parent.encoded, result);
            if (!digest.has_value()) {
                return result;
            }
            if (!verifyEcdsa(crypto_, currentKey, *child.signature, *digest,
                             result)) {
                return result;
            }
            currentKey = child.toBeSigned.verifyKeyIndicator.verificationKey;
        } else {
            if (!crypto_.reconstructImplicit) {
                fail(result, ErrorCode::ImplicitReconstructionFailed,
                     "implicit certificate requires a reconstruction callback");
                return result;
            }
            if (child.toBeSigned.verifyKeyIndicator.isVerificationKey) {
                fail(result, ErrorCode::BadCertificateType,
                     "implicit certificate carries a verification key");
                return result;
            }
            auto childHash =
                checkedSha256(crypto_.sha256, child.encoded, result);
            if (!childHash.has_value()) {
                return result;
            }
            ImplicitReconstructionInput input;
            input.certificateEncoding = child.encoded;
            input.certificateHash = *childHash;
            input.curve =
                child.toBeSigned.verifyKeyIndicator.reconstructionValue.curve;
            input.reconstructionValue =
                child.toBeSigned.verifyKeyIndicator.reconstructionValue;
            input.issuerKey = currentKey;
            input.issuerId = chain.ids[i];

            auto reconstructed = crypto_.reconstructImplicit(input);
            if (!reconstructed.has_value()) {
                fail(result, ErrorCode::ImplicitReconstructionFailed,
                     "implicit certificate public key reconstruction failed");
                return result;
            }
            if (!isNist(reconstructed->curve) ||
                reconstructed->curve != input.curve) {
                fail(result, ErrorCode::ImplicitReconstructionFailed,
                     "reconstructed key has an unexpected curve");
                return result;
            }
            currentKey = *reconstructed;
        }
    }

    // SignedData signature uses the leaf key and SHA-256(tbsData) +
    // SHA-256(full signer certificate).
    auto messageDigest =
        signatureDigest(crypto_, data.tbsEncoded, leaf.encoded, result);
    if (messageDigest.has_value()) {
        (void)verifyEcdsa(crypto_, currentKey, data.signature,
                          *messageDigest, result);
    }

    // Message PSID / SSP authorization against the leaf appPermissions.
    const HeaderInfo& header = data.tbsData.headerInfo;
    const auto& appPermissions = leaf.toBeSigned.appPermissions;
    bool psidAuthorized = false;
    bool sspAuthorized = false;
    if (appPermissions.has_value()) {
        for (const auto& entry : *appPermissions) {
            if (entry.psid != header.psid) {
                continue;
            }
            psidAuthorized = true;
            if (sspAuthorizesMessage(entry, options.messageSsp)) {
                sspAuthorized = true;
                break;
            }
        }
    }
    if (!psidAuthorized) {
        fail(result, ErrorCode::PermissionNotGranted,
             "leaf certificate appPermissions do not grant HeaderInfo.psid");
    } else if (!sspAuthorized && options.messageSsp.has_value()) {
        fail(result, ErrorCode::SspNotGranted,
             "claimed SSP is not authorized by the leaf appPermissions");
    }

    // Message generation time and location must be within the leaf scope.
    if (!header.generationTime.has_value()) {
        if (options.requireGenerationTime) {
            fail(result, ErrorCode::MessageTimeMissing,
                 "HeaderInfo.generationTime is required");
        }
    } else {
        (void)isMessageTimeInValidity(leaf, *header.generationTime, result);
        if (header.expiryTime.has_value() &&
            *header.expiryTime < *header.generationTime) {
            fail(result, ErrorCode::MessageTimeOutOfRange,
                 "HeaderInfo.expiryTime precedes generationTime");
        }
    }

    if (leaf.toBeSigned.region.has_value()) {
        if (!header.generationLocation.has_value()) {
            if (options.requireGenerationLocation) {
                fail(result, ErrorCode::MessageLocationMissing,
                     "leaf is geographically bounded but message has no "
                     "generationLocation");
            }
        } else if (!leaf.toBeSigned.region->containsPoint(
                       header.generationLocation->position)) {
            fail(result, ErrorCode::MessageLocationOutOfRange,
                 "HeaderInfo.generationLocation is outside the leaf region");
        }
    }

    result.ok = result.failures.empty();
    return result;
}

} // namespace cv2x
