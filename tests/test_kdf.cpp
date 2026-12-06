#include "test_framework.hpp"
#include "test_helpers.hpp"

#include "hdcp23/kdf.hpp"

using namespace hdcp23;
using namespace hdcp23_test;

HDCP_TEST(hdcp_kdf_matches_independent_crypto_vectors) {
    const Key128 km = hex_array<16>("00112233445566778899aabbccddeeff");
    const Random64 r_tx = hex_array<8>("0102030405060708");
    const Random64 r_rx = hex_array<8>("1112131415161718");
    const Random64 r_n = hex_array<8>("2122232425262728");
    const Random64 zero_rn{};

    const Key128 expected_dkey0 = hex_array<16>("d93dff0fb56cf0da7e43fa82f3d91a5f");
    const Key128 expected_dkey1 = hex_array<16>("9932354904ddc20245aad407cf0926f1");
    const Key128 expected_dkey2 = hex_array<16>("8082e23c2258e669af530b8223b03adf");

    CHECK_EQ(derive_dkey(km, r_tx, r_rx, zero_rn, 0), expected_dkey0);
    CHECK_EQ(derive_dkey(km, r_tx, r_rx, zero_rn, 1), expected_dkey1);

    const KdMaterial kd_material = derive_kd(km, r_tx, r_rx);
    CHECK_EQ(kd_material.dkey0, expected_dkey0);
    CHECK_EQ(kd_material.dkey1, expected_dkey1);
    CHECK_EQ(kd_material.kd,
             hex_array<32>("d93dff0fb56cf0da7e43fa82f3d91a5f9932354904ddc20245aad407cf0926f1"));

    const Key128 dkey2 = derive_dkey2(km, r_tx, r_rx, r_n);
    CHECK_EQ(dkey2, expected_dkey2);

    const Capabilities tx_caps{0x02, 0x00, 0x01};
    const Capabilities rx_caps{0x02, 0x00, 0x02};
    const Hmac256 expected_h = hex_array<32>(
        "e73a1f59310af22b0902a49842dcb9d2901f82cc865259ed48cdae3580dddd4c");
    CHECK_EQ(compute_h_prime(0x0102030405060708ULL, 0x1112131415161718ULL, tx_caps, rx_caps,
                            kd_material.kd),
             expected_h);

    const Hmac256 expected_l = hex_array<32>(
        "8cc00d390954c072d9944225d6b84e256e00a614e78388cea507ff1cb8454302");
    CHECK_EQ(compute_l_prime(kd_material.kd, r_n), expected_l);

    const Key128 ks = hex_array<16>("aabbccddeeff00112233445566778899");
    const Key128 expected_eks = hex_array<16>("2a392ee1cca7e6789c725cc350d1a55e");
    CHECK_EQ(encrypt_session_key(dkey2, r_rx, ks), expected_eks);
    CHECK_EQ(decrypt_session_key(dkey2, r_rx, expected_eks), ks);
}
