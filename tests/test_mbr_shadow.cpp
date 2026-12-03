#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "opal_test.hpp"
#include "tcg_opal/tcg_opal.hpp"

using namespace tcg::opal;

OPAL_TEST(sha256_known_vectors_and_constant_time) {
    const Sha256Digest abc = sha256String("abc");
    OPAL_CHECK_EQ(toHex(abc),
                  std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    const Sha256Digest empty = sha256(ByteView{});
    OPAL_CHECK_EQ(toHex(empty),
                  std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));

    const std::vector<Byte> a{1, 2, 3};
    const std::vector<Byte> b{1, 2, 3};
    const std::vector<Byte> c{1, 2, 4};
    OPAL_CHECK(constantTimeEqual(ByteView(a), ByteView(b)));
    OPAL_CHECK(!constantTimeEqual(ByteView(a), ByteView(c)));
    OPAL_CHECK(!constantTimeEqual(ByteView(a), ByteView(std::vector<Byte>{1, 2})));
}

OPAL_TEST(mbr_shadow_seal_verify_and_patch) {
    MbrShadowArea shadow(4096);
    OPAL_CHECK(!shadow.provisioned());
    OPAL_CHECK_EQ(shadow.bootVerify().code(), OpalError::MbrNotProvisioned);

    std::vector<Byte> image(512);
    for (std::size_t i = 0; i < image.size(); ++i) {
        image[i] = static_cast<Byte>(i & 0xFF);
    }
    // Simulate an MBR signature at sector end.
    image[510] = 0x55;
    image[511] = 0xAA;

    OPAL_CHECK_OK(shadow.provision(ByteView(image)));
    OPAL_CHECK(shadow.provisioned());
    OPAL_CHECK_EQ(shadow.manifest().version, 1u);
    OPAL_CHECK(shadow.verifyIntegrity());
    OPAL_CHECK_OK(shadow.bootVerify());

    Result<std::vector<Byte>> view = shadow.readView();
    OPAL_CHECK_OK(view);
    OPAL_CHECK((view.value() == image));

    // Authenticated-style patch refreshes the manifest.
    const std::vector<Byte> patch{0xDE, 0xAD, 0xBE, 0xEF};
    OPAL_CHECK_OK(shadow.patch(128, ByteView(patch)));
    OPAL_CHECK_EQ(shadow.manifest().version, 2u);
    OPAL_CHECK(shadow.verifyIntegrity());
    OPAL_CHECK_EQ(shadow.storage()[128], 0xDE);
    OPAL_CHECK_EQ(shadow.storage()[131], 0xEF);
}

OPAL_TEST(mbr_shadow_detects_offline_tampering) {
    MbrShadowArea shadow(4096);
    std::vector<Byte> image(512, 0x42);
    OPAL_CHECK_OK(shadow.provision(ByteView(image)));
    const Sha256Digest sealedDigest = shadow.manifest().digest;

    // Attacker flips one byte in the served shadow without updating the manifest.
    shadow.simulateMediaTamper(200, 0x01);
    OPAL_CHECK(!shadow.verifyIntegrity());
    OPAL_CHECK_EQ(shadow.bootVerify().code(), OpalError::MbrTampered);
    // The sealed manifest is untouched; only the recomputed digest diverges.
    OPAL_CHECK(constantTimeEqual(sealedDigest, shadow.manifest().digest));
    OPAL_CHECK(!constantTimeEqual(sha256(ByteView(shadow.storage())), sealedDigest));

    // A second mutation at another offset is also detected.
    shadow.simulateMediaTamper(511, 0x80);
    OPAL_CHECK_EQ(shadow.bootVerify().code(), OpalError::MbrTampered);
}

OPAL_TEST(mbr_shadow_bounds_and_unprovisioned_writes) {
    MbrShadowArea shadow(256);
    const std::vector<Byte> tooLarge(257, 0);
    OPAL_CHECK_EQ(shadow.provision(ByteView(tooLarge)).code(), OpalError::MbrBounds);

    std::vector<Byte> image(256, 0);
    OPAL_CHECK_OK(shadow.provision(ByteView(image)));
    const std::vector<Byte> patch{1, 2, 3, 4};
    OPAL_CHECK_EQ(shadow.patch(253, ByteView(patch)).code(), OpalError::MbrBounds);
    OPAL_CHECK_EQ(shadow.patch(0, ByteView{}).code(), OpalError::Ok);

    MbrShadowArea fresh(512);
    OPAL_CHECK_EQ(fresh.patch(0, ByteView(patch)).code(), OpalError::MbrNotProvisioned);
    OPAL_CHECK_EQ(fresh.readView().code(), OpalError::MbrNotProvisioned);
}
