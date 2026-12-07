#pragma once

#include "bissca/biss_messages.hpp"

// Deterministic test fixtures. The RSA-2048 keypair and the OAEP-SHA-256
// ciphertext vector were generated OUTSIDE this library by
// tools/gen_test_fixture.js (Node bundled OpenSSL). They are fixed, public
// test-only values (no real credential), and let the native big-int/OAEP code
// be cross-checked against an independent implementation.

namespace bissca_test::fixtures {

inline const char* kRsaNHex =
    "bffc0555069113ca3e992a1093c100e65d909df787898bd356942b10b25ee8d"
    "8438ab0a2ebe76038f0532d04dbd998dedfc4ddaaec3cb93fbd353c36e7c8"
    "5568d03c219839ca566f9e9ba25caf6329849b8cbe072765d9c89ca9386bf0"
    "0546012701840f07b57ddad9b5284269409da5e8d0f4ecd4ade519b406c717"
    "ce8662d1be6c1844936f0b7ac7e8ca244f2ab68152096b720eae147d816e90"
    "befcc2b1f197e1423f3d43144c056c9aef33bf48718bbf2473b12dde5c2303"
    "b7b55dced030259f015722eb50ed96c443d3ebcb99530c819168485f464275d"
    "265ca080e7a2cdb5ae543be3c9e3304e098e2bacd91ad31b5178f2b1f0a333d"
    "8a4837167bc059";

inline const char* kRsaDHex =
    "04ef98dfaa365915884565eb6cc5bd17cf24707ff1d4da3016054e494f7c09"
    "1d44a39dbde5eb5f81fdec20dd0e3dcd29aa193cb04018371491bbd071f7c4"
    "ad8279d1194ad99884c9f9a0562784785be91d85315e61224e9be86ae1891a8"
    "fe37aff3006d4ca9852aad43c58136e0893e25fe6c86c9d880b85a7c736aa4"
    "611c131087f5685edc02ad5bede93febee974a074361c10db956a9a7cce0319"
    "44f31f22e89a6308379158fb732d592fea4709ef56e5714e643521ec71a8730"
    "19f48c33a9081320b3d06703f4e7f77d32e6b4decbac62c51b1368a29189c5"
    "97fe89b68d6cb297ebcd26475553127ac754a49bfea3dacce51898f58f19288"
    "e40d72f7d231";

// OAEP-SHA256 ciphertext produced by OpenSSL (via Node) for kOaepEswHex.
inline const char* kOaepCtHex =
    "3cb6bcd8ca5683b914b964beaeeee7222ac45da2d4e1ab53039dfac2e51f13"
    "d51c9ac5a6bf409e55e43f4ee73dc34ed4a83d54a355f08c897a436e07a319"
    "518e13402554ab940abca093c10860626211fde27a910e83692cf81f543962"
    "ce7c6ca9ab1281c6f83ef0d8b8849a5642e34a691e10be9b068f6cc167323f"
    "f7bdeadaa357e1e9de6e8b8f1dbad31aa2ce650f9157de5b926c8dcb6fe169"
    "a8801da62d448b734f7411c1ae830ad205717c8581ecd1a40caeb2f21a4510"
    "87b3a758648fefa15b47fd217a23cb5377e56fdd11dcb2bfb7933e2c8c3693"
    "cd1ba9c1997176ecb44661c356ca68105138bbe7f410a8be443b2ddd28a98f"
    "298a7a10b0e25bba";

inline const char* kOaepEswHex = "0102030405060708090a0b0c0d0e0f10";

inline bissca::RsaPublicKey publicKey() {
    return bissca::rsaPublicKeyFromHex(kRsaNHex, 65537);
}

inline bissca::RsaPrivateKey privateKey() {
    return bissca::rsaPrivateKeyFromHex(kRsaNHex, kRsaDHex, 65537);
}

// A deterministic receiver identity whose digest/index are used by EMM tests.
inline bissca::ReceiverIdentity receiver() {
    bissca::ReceiverIdentity r;
    r.id = bissca::fromHex("5243562d303030312d424953534341"); // "RCV-0001-BISSCA"
    r.index = 7;
    return r;
}

} // namespace bissca_test::fixtures
