#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace gsb::mesh;
using namespace gsb::mesh::test_support;

int run_crypto_tests() {
    TestContext ctx("crypto");
    const AesEcbCallback aes = test_aes_callback();

    {
        const AesKey key = hex_key("000102030405060708090a0b0c0d0e0f");
        const AesBlock input = hex_key("00112233445566778899aabbccddeeff");
        AesBlock output{};
        MeshStatus status = aes_ecb_block(aes, key, input, output);
        GSB_CHECK_EQ(ctx, status, MeshStatus::Ok);
        GSB_CHECK_EQ(ctx, to_hex(ByteSpan(output)),
                     std::string("69c4e0d86a7b0430d8cdb78070b4c55a"));
    }

    {
        const AesKey key = hex_key("2b7e151628aed2a6abf7158809cf4f3c");
        struct Vector {
            const char* message;
            const char* expected;
        };
        const Vector vectors[] = {
            {"", "bb1d6929e95937287fa37d129b756746"},
            {"6bc1bee22e409f96e93d7e117393172a",
             "070a16b46b4d4144f79bdd9dd04a287c"},
            {"6bc1bee22e409f96e93d7e117393172a"
             "ae2d8a571e03ac9c9eb76fac45af8e51"
             "30c81c46a35ce411",
             "dfa66747de9ae63030ca32611497c827"},
            {"6bc1bee22e409f96e93d7e117393172a"
             "ae2d8a571e03ac9c9eb76fac45af8e51"
             "30c81c46a35ce411e5fbc1191a0a52ef"
             "f69f2445df4f9b17ad2b417be66c3710",
             "51f0bebf7e3b9d92fc49741779363cfe"},
        };
        for (const Vector& vector : vectors) {
            Bytes message = hex_bytes(vector.message);
            AesBlock mac{};
            MeshStatus status = aes_cmac(aes, key, message, mac);
            GSB_CHECK_EQ(ctx, status, MeshStatus::Ok);
            GSB_CHECK_EQ(ctx, to_hex(ByteSpan(mac)), std::string(vector.expected));
        }
    }

    {
        const AesKey net_key = hex_key("7dd7364cd842ad18c17c2b820c84c3d6");
        NetKeyMaterial material{};
        MeshStatus status = derive_primary_network_material(aes, net_key, material);
        GSB_CHECK_EQ(ctx, status, MeshStatus::Ok);
        GSB_CHECK(ctx, (material.nid & 0x80u) == 0);
        GSB_CHECK(ctx, !to_hex(ByteSpan(material.encryption_key)).empty());
        GSB_CHECK(ctx, !to_hex(ByteSpan(material.privacy_key)).empty());
        GSB_CHECK(ctx, material.encryption_key != material.privacy_key);

        NetKeyMaterial again{};
        GSB_CHECK_EQ(ctx, derive_primary_network_material(aes, net_key, again),
                     MeshStatus::Ok);
        GSB_CHECK(ctx, material.nid == again.nid);
        GSB_CHECK(ctx, material.encryption_key == again.encryption_key);
        GSB_CHECK(ctx, material.privacy_key == again.privacy_key);
    }

    {
        const AesKey app_key = hex_key("000102030405060708090a0b0c0d0e0f");
        Byte aid = 0xff;
        MeshStatus status = derive_k4_aid(aes, app_key, aid);
        GSB_CHECK_EQ(ctx, status, MeshStatus::Ok);
        GSB_CHECK(ctx, aid <= 0x3f);
        Byte other_aid = 0xff;
        GSB_CHECK_EQ(ctx, derive_k4_aid(aes, app_key, other_aid), MeshStatus::Ok);
        GSB_CHECK_EQ(ctx, aid, other_aid);

        const AesKey missing{};
        AesEcbCallback bad_callback{};
        GSB_CHECK_EQ(ctx, derive_k4_aid(bad_callback, missing, aid),
                     MeshStatus::AesCallbackMissing);
    }

    {
        const Nonce13 nonce = make_application_nonce(false, 0x645849, 0x1201,
                                                     0xc002, 0x58437af2u);
        GSB_CHECK_EQ(ctx, nonce[0], 0x01);
        GSB_CHECK_EQ(ctx, nonce[1], 0x00);
        GSB_CHECK_EQ(ctx, read_be24(nonce.data() + 2), 0x645849u);
        GSB_CHECK_EQ(ctx, read_be16(nonce.data() + 5), 0x1201u);
        GSB_CHECK_EQ(ctx, read_be16(nonce.data() + 7), 0xc002u);
        GSB_CHECK_EQ(ctx, read_be32(nonce.data() + 9), 0x58437af2u);

        const Nonce13 network_nonce = make_network_nonce(true, 0x05, 0x645849,
                                                         0x1201, 0x58437af2u);
        GSB_CHECK_EQ(ctx, network_nonce[0], 0x00);
        GSB_CHECK_EQ(ctx, network_nonce[1], 0x85);
        GSB_CHECK_EQ(ctx, read_be24(network_nonce.data() + 2), 0x645849u);
        GSB_CHECK_EQ(ctx, read_be16(network_nonce.data() + 5), 0x1201u);
        GSB_CHECK_EQ(ctx, read_be32(network_nonce.data() + 7), 0x58437af2u);
    }

    {
        const AesKey key = hex_key("112233445566778899aabbccddeeff00");
        const Nonce13 nonce = make_network_nonce(false, 4, 0x123456, 0x1201, 7);
        Bytes plaintext = hex_bytes("00020102030405060708090a0b0c");
        Bytes ciphertext;
        Bytes tag;
        MeshStatus status = ccm_seal(aes, key, nonce, plaintext, {}, 4,
                                     ciphertext, tag);
        GSB_CHECK_EQ(ctx, status, MeshStatus::Ok);
        GSB_CHECK_EQ(ctx, ciphertext.size(), plaintext.size());
        GSB_CHECK_EQ(ctx, tag.size(), 4u);
        GSB_CHECK(ctx, ciphertext != plaintext);

        Bytes recovered;
        status = ccm_open(aes, key, nonce, ciphertext, {}, tag, recovered);
        GSB_CHECK_EQ(ctx, status, MeshStatus::Ok);
        GSB_CHECK_EQ(ctx, recovered, plaintext);

        Bytes bad_tag = tag;
        bad_tag[0] ^= 0x01;
        status = ccm_open(aes, key, nonce, ciphertext, {}, bad_tag, recovered);
        GSB_CHECK_EQ(ctx, status, MeshStatus::MicMismatch);
    }

    return ctx.finish();
}
