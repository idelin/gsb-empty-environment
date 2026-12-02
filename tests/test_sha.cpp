#include "spdmv_test.hpp"

#include <cstring>
#include <string>

#include "spdmv/spdmv.hpp"

using namespace spdmv;

SPDMV_TEST(sha256_nist_vectors) {
    CHECK_EQ(toHex(sha256(Bytes{})),
             std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK_EQ(toHex(sha256(reinterpret_cast<const uint8_t*>("abc"), 3)),
             std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    const std::string longMsg =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK_EQ(toHex(sha256(reinterpret_cast<const uint8_t*>(longMsg.data()),
                          longMsg.size())),
             std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
}

SPDMV_TEST(sha384_nist_vectors) {
    CHECK_EQ(toHex(sha384(Bytes{})),
             std::string("38b060a751ac96384cd9327eb1b1e36a21fdb71114be07434c0cc7bf63f6e1da"
                         "274edebfe76f65fbd51ad2f14898b95b"));
    CHECK_EQ(toHex(sha384(reinterpret_cast<const uint8_t*>("abc"), 3)),
             std::string("cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed"
                         "8086072ba1e7cc2358baeca134c825a7"));
}

SPDMV_TEST(sha_incremental_matches_oneshot) {
    const std::string msg = "the quick brown fox jumps over the lazy dog";
    for (HashAlgo algo : {HashAlgo::Sha256, HashAlgo::Sha384}) {
        Bytes expected = hashOnce(builtinHashApi(), algo,
                                  reinterpret_cast<const uint8_t*>(msg.data()),
                                  msg.size());
        IncrementalHash hasher(builtinHashApi(), algo);
        // Feed in awkward fragments to exercise buffering/block handling.
        hasher.update(reinterpret_cast<const uint8_t*>(msg.data()), 1);
        hasher.update(reinterpret_cast<const uint8_t*>(msg.data() + 1), 13);
        hasher.update(reinterpret_cast<const uint8_t*>(msg.data() + 14),
                      msg.size() - 14);
        Bytes got = hasher.finalize();
        CHECK_EQ(got.size(), hashDigestSize(algo));
        CHECK_TRUE(constantTimeEqual(got.data(), expected.data(), got.size()));
    }
}

SPDMV_TEST(hmac_sha256_rfc4231_case1) {
    Bytes key(20, 0x0b);
    const std::string data = "Hi There";
    Bytes mac = hmacSha2(builtinHashApi(), HashAlgo::Sha256,
                         key.data(), key.size(),
                         reinterpret_cast<const uint8_t*>(data.data()),
                         data.size());
    CHECK_EQ(toHex(mac),
             std::string("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));
}

SPDMV_TEST(hmac_sha384_basic) {
    // Known answer generated with Node crypto (HMAC-SHA384, key="key",
    // message="The quick brown fox jumps over the lazy dog").
    const std::string key = "key";
    const std::string data = "The quick brown fox jumps over the lazy dog";
    Bytes mac = hmacSha2(builtinHashApi(), HashAlgo::Sha384,
                         reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                         reinterpret_cast<const uint8_t*>(data.data()), data.size());
    CHECK_EQ(mac.size(), 48u);
    CHECK_EQ(toHex(mac),
             std::string("d7f4727e2c0b39ae0f1e40cc96f60242d5b7801841cea6fc592c5d3e1ae50700582a"
                         "96cf35e1e554995fe4e03381c237"));
}
