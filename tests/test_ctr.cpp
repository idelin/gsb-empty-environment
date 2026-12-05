#include "test_framework.hpp"

#include "mioty/ctr.hpp"
#include "mioty/common.hpp"

using namespace mioty;

MIOTY_TEST_CASE(crypto_ctr_counter_block_layout) {
    const Eui64 eui = euiFromHex("00:11:22:33:44:55:66:77");
    auto block = makeCtrCounterBlock(eui, 0x0000002Au, Direction::Uplink, 0);
    MIOTY_CHECK(bytesToHex(block.data(), 16) == "00112233445566770000002a00000000");

    auto down = makeCtrCounterBlock(eui, 0x0000002Au, Direction::Downlink, 0);
    MIOTY_CHECK(down[12] == 0x80);
    MIOTY_CHECK(bytesToHex(down.data(), 16) == "00112233445566770000002a80000000");

    auto second = makeCtrCounterBlock(eui, 0x0000002Au, Direction::Uplink, 0x010203u);
    MIOTY_CHECK(second[13] == 0x01);
    MIOTY_CHECK(second[14] == 0x02);
    MIOTY_CHECK(second[15] == 0x03);
}

MIOTY_TEST_CASE(crypto_ctr_kat_against_openssl_reference) {
    // Vectors generated independently with Node crypto (OpenSSL AES-128-ECB)
    // using the same EUI/counter/direction/block-index construction.
    const Bytes key = hexToBytes("000102030405060708090a0b0c0d0e0f");
    const Eui64 eui = euiFromHex("0011223344556677");
    Bytes plain(64);
    for (int i = 0; i < 64; ++i) plain[i] = static_cast<std::uint8_t>(i);

    Bytes cipher;
    MIOTY_CHECK(aes128CtrCrypt(key, eui, 42, Direction::Uplink, plain, cipher) ==
               Error::Ok);
    MIOTY_CHECK(cipher.size() == 64);
    MIOTY_CHECK(bytesToHex(cipher) ==
               "415e0f6fe9d0a1ab663110ec8b5cf9a7"
               "72988a413acb6fab765f35dce8c9704c"
               "3c07cabff5bf155f29d430cab2868c24"
               "823ab6b1658bbca846d7c96d42daf3f7");

    Bytes down;
    MIOTY_CHECK(aes128CtrCrypt(key, eui, 42, Direction::Downlink, plain, down) ==
               Error::Ok);
    MIOTY_CHECK(bytesToHex(down) ==
               "5acd93703dcf40af42f6a9fe5f109fdf"
               "c96a847114fb502a54e659ac94d2ea71"
               "0c0586580a1c5e9be6378e22dda59ab8"
               "c2fb81dd7a7c57640633db1318373716");

    Bytes counter43;
    MIOTY_CHECK(aes128CtrCrypt(key, eui, 43, Direction::Uplink, plain, counter43) ==
               Error::Ok);
    MIOTY_CHECK(bytesToHex(counter43) ==
               "24f06c611741a60f57db4ef9ba8da44c"
               "ce6fe6393f9676a9b2649bbfb3c1a48c"
               "10bc05f7fd8a24f7e2703b2f84f7cb38"
               "f2d85a9eaed4b4e39689368476608f5b");
}

MIOTY_TEST_CASE(crypto_ctr_kat_short_17_bytes) {
    const Bytes key = hexToBytes("000102030405060708090a0b0c0d0e0f");
    const Eui64 eui = euiFromHex("0011223344556677");
    const char* text = "MIOTY-TS-UNB-0123";
    const Bytes plain(reinterpret_cast<const std::uint8_t*>(text),
                      reinterpret_cast<const std::uint8_t*>(text) + 17);
    Bytes cipher;
    MIOTY_CHECK(aes128CtrCrypt(key, eui, 7, Direction::Downlink, plain, cipher) ==
               Error::Ok);
    MIOTY_CHECK(bytesToHex(cipher) == "dd703e31724b6e3bfe9408ffc6606e52ea");

    Bytes recovered;
    MIOTY_CHECK(aes128CtrCrypt(key, eui, 7, Direction::Downlink, cipher, recovered) ==
               Error::Ok);
    MIOTY_CHECK(recovered == plain);
}

MIOTY_TEST_CASE(crypto_ctr_roundtrip_lengths_and_binding) {
    const Bytes key = hexToBytes("0f0e0d0c0b0a09080706050403020100");
    const Eui64 euiA = euiFromHex("0102030405060708");
    const Eui64 euiB = euiFromHex("0102030405060709");

    const std::size_t lengths[] = {0u, 1u, 15u, 16u, 17u, 31u, 32u, 33u, 100u, 511u};
    for (std::size_t len : lengths) {
        Bytes plain(len);
        for (std::size_t i = 0; i < len; ++i) plain[i] = static_cast<std::uint8_t>(i * 13 + 7);
        Bytes cipher;
        MIOTY_CHECK(aes128CtrCrypt(key, euiA, 1000, Direction::Uplink, plain, cipher) ==
                   Error::Ok);
        MIOTY_CHECK(cipher.size() == len);
        Bytes recovered;
        MIOTY_CHECK(aes128CtrCrypt(key, euiA, 1000, Direction::Uplink, cipher, recovered) ==
                   Error::Ok);
        MIOTY_CHECK(recovered == plain);
    }

    const Bytes plain(48, 0x5A);
    Bytes sameA1, sameA2, otherEui, otherCounter, otherDir;
    aes128CtrCrypt(key, euiA, 1000, Direction::Uplink, plain, sameA1);
    aes128CtrCrypt(key, euiA, 1000, Direction::Uplink, plain, sameA2);
    aes128CtrCrypt(key, euiB, 1000, Direction::Uplink, plain, otherEui);
    aes128CtrCrypt(key, euiA, 1001, Direction::Uplink, plain, otherCounter);
    aes128CtrCrypt(key, euiA, 1000, Direction::Downlink, plain, otherDir);
    MIOTY_CHECK(sameA1 == sameA2);
    MIOTY_CHECK(sameA1 != otherEui);
    MIOTY_CHECK(sameA1 != otherCounter);
    MIOTY_CHECK(sameA1 != otherDir);

    MIOTY_CHECK(aes128CtrCrypt(Bytes(15, 0x01), euiA, 1, Direction::Uplink, plain, sameA1) ==
               Error::BadKeyLength);
}
