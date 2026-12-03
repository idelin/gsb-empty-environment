#ifndef CV2X_CRYPTO_HPP
#define CV2X_CRYPTO_HPP

#include <functional>
#include <optional>

#include "cv2x/common.hpp"

namespace cv2x {

enum class Curve {
    NistP256,
    NistP384,
    BrainpoolP256r1,
    BrainpoolP384r1,
};

enum class PointForm {
    XOnly,
    Fill,
    CompressedY0,
    CompressedY1,
    Uncompressed,
};

struct EccPoint {
    Curve curve = Curve::NistP256;
    PointForm form = PointForm::XOnly;
    Bytes x;
    Bytes y;
};

struct PublicVerificationKey {
    Curve curve = Curve::NistP256;
    EccPoint point;
};

struct EcdsaSignature {
    Curve curve = Curve::NistP256;
    EccPoint r;
    Bytes s;

    Bytes rValue() const noexcept { return r.x; }
};

struct ImplicitReconstructionInput {
    // Full COER encoding of the implicit CertificateBase, including the
    // 0x00 preamble and omitting the absent signature.
    Bytes certificateEncoding;
    // SHA-256 of certificateEncoding (the whole-certificate hash).
    Bytes certificateHash;
    Curve curve = Curve::NistP256;
    EccPoint reconstructionValue;
    PublicVerificationKey issuerKey;
    HashedId8 issuerId;
};

using Sha256Fn = std::function<Bytes(const Bytes&)>;
using VerifyEcdsaFn =
    std::function<bool(const PublicVerificationKey& key,
                       const Bytes& digest,
                       const EcdsaSignature& signature)>;
using ReconstructImplicitFn =
    std::function<std::optional<PublicVerificationKey>(
        const ImplicitReconstructionInput& input)>;

// All cryptography is host-injected.  The library never calls OpenSSL or any
// other external implementation.  A host using OpenSSL would implement these
// callbacks in a few lines; the bundled tests use a deterministic test double.
struct CryptoProvider {
    Sha256Fn sha256;
    VerifyEcdsaFn verifyEcdsa;
    ReconstructImplicitFn reconstructImplicit;

    bool usable() const {
        return static_cast<bool>(sha256) && static_cast<bool>(verifyEcdsa);
    }
};

} // namespace cv2x

#endif // CV2X_CRYPTO_HPP
