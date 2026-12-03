#include "test_crypto.hpp"
#include "test_framework.hpp"

namespace eapaka_test {

using namespace eapaka;

namespace {

template <std::size_t N>
FixedBytes<N> repeated_byte(Byte value) {
    FixedBytes<N> result{};
    result.fill(value);
    return result;
}

Bytes prf_prime_reference(ByteView key, ByteView seed, std::size_t length) {
    Bytes output;
    FixedBytes<32> previous{};
    for (Byte counter = 1; output.size() < length; ++counter) {
        Bytes message;
        if (counter == 1) {
            message.assign(seed.data, seed.data + seed.size);
        } else {
            message.insert(message.end(), previous.begin(), previous.end());
            message.insert(message.end(), seed.data, seed.data + seed.size);
        }
        message.push_back(counter);
        FixedBytes<32> block = test_hmac_sha256(key, ByteView{message});
        output.insert(output.end(), block.begin(), block.end());
        previous = block;
    }
    output.resize(length);
    return output;
}

}  // namespace

void run_kdf_tests(TestRunner& runner) {
    const FixedBytes<16> ck = repeated_byte<16>(0xc0);
    const FixedBytes<16> ik = repeated_byte<16>(0xb0);
    const FixedBytes<6> sqn_xor_ak = repeated_byte<6>(0xa0);
    const Bytes network = as_bytes("WLAN");
    const Bytes identity = as_bytes("0555444333222111");

    DeriveKeysRequest request;
    request.ck = ck;
    request.ik = ik;
    request.network_name = ByteView{network};
    request.sqn_xor_ak = ByteView{sqn_xor_ak};
    request.identity = ByteView{identity};
    request.kdf = 1;

    KeyMaterial keys;
    Status status = derive_aka_prime_keys(test_hmac(), request, keys);
    TEST_CHECK_STATUS(runner, status);
    TEST_CHECK_EQ(runner, keys.mk.size(), 208U);
    TEST_CHECK(keys.k_encr != FixedBytes<16>{});
    TEST_CHECK(keys.k_aut != FixedBytes<32>{});
    TEST_CHECK(keys.msk != FixedBytes<64>{});
    TEST_CHECK(keys.emsk != FixedBytes<64>{});
    TEST_CHECK(!constant_time_equal(keys.msk.data(), keys.emsk.data(), 64));

    Bytes ck_ik_key;
    ck_ik_key.insert(ck_ik_key.end(), ck.begin(), ck.end());
    ck_ik_key.insert(ck_ik_key.end(), ik.begin(), ik.end());

    Bytes ck_ik_seed;
    ck_ik_seed.push_back(0x20);
    ck_ik_seed.insert(ck_ik_seed.end(), network.begin(), network.end());
    FixedBytes<2> network_length{};
    store_be16(network_length.data(), static_cast<std::uint16_t>(network.size()));
    ck_ik_seed.insert(ck_ik_seed.end(), network_length.begin(), network_length.end());
    ck_ik_seed.insert(ck_ik_seed.end(), sqn_xor_ak.begin(), sqn_xor_ak.end());
    FixedBytes<2> sqn_length{};
    store_be16(sqn_length.data(), 6);
    ck_ik_seed.insert(ck_ik_seed.end(), sqn_length.begin(), sqn_length.end());

    const FixedBytes<32> ck_ik_digest =
        test_hmac_sha256(ByteView{ck_ik_key}, ByteView{ck_ik_seed});
    TEST_CHECK(constant_time_equal(keys.ck_prime.data(), ck_ik_digest.data(), 16));
    TEST_CHECK(constant_time_equal(keys.ik_prime.data(), ck_ik_digest.data() + 16, 16));

    Bytes prf_key;
    prf_key.insert(prf_key.end(), keys.ik_prime.begin(), keys.ik_prime.end());
    prf_key.insert(prf_key.end(), keys.ck_prime.begin(), keys.ck_prime.end());
    Bytes prf_seed = as_bytes("EAP-AKA'");
    prf_seed.insert(prf_seed.end(), identity.begin(), identity.end());
    const Bytes expected_mk = prf_prime_reference(ByteView{prf_key}, ByteView{prf_seed}, 208);
    TEST_CHECK(keys.mk == expected_mk);

    TEST_CHECK(constant_time_equal(keys.k_encr.data(), keys.mk.data(), 16));
    TEST_CHECK(constant_time_equal(keys.k_aut.data(), keys.mk.data() + 16, 32));
    TEST_CHECK(constant_time_equal(keys.k_re.data(), keys.mk.data() + 48, 32));
    TEST_CHECK(constant_time_equal(keys.msk.data(), keys.mk.data() + 80, 64));
    TEST_CHECK(constant_time_equal(keys.emsk.data(), keys.mk.data() + 144, 64));

    KeyMaterial kdf2_keys;
    request.kdf = 2;
    TEST_CHECK_STATUS(runner, derive_aka_prime_keys(test_hmac(), request, kdf2_keys));
    TEST_CHECK(!constant_time_equal(keys.k_aut.data(), kdf2_keys.k_aut.data(), 32));

    FrameEncoder encoder(EapCode::Response, 0x42, AkaSubtype::Challenge);
    encoder.add_attribute(AttributeType::Res, Bytes(8, 0x5a));
    encoder.add_mac_placeholder();
    Bytes frame = encoder.finish();
    TEST_CHECK_STATUS(runner, seal_frame_mac(frame, ByteView{keys.k_aut}, test_hmac()));

    ParsedFrame parsed;
    TEST_CHECK_STATUS(runner, decode_frame(ByteView{frame}, parsed));
    ByteView received_mac(parsed.mac()->value.data(), 16);
    bool valid = false;
    TEST_CHECK_STATUS(runner, verify_frame_mac(test_hmac(), ByteView{keys.k_aut},
                                                ByteView{frame}, received_mac, valid));
    TEST_CHECK(valid);

    Bytes tampered = frame;
    const std::size_t mac_offset = parsed.mac()->offset + 2;
    tampered[mac_offset] ^= 0x01;
    ParsedFrame tampered_parsed;
    TEST_CHECK_STATUS(runner, decode_frame(ByteView{tampered}, tampered_parsed));
    bool tampered_valid = true;
    TEST_CHECK_STATUS(runner, verify_frame_mac(
                                  test_hmac(), ByteView{keys.k_aut}, ByteView{tampered},
                                  ByteView{tampered_parsed.mac()->value.data(), 16},
                                  tampered_valid));
    TEST_CHECK(!tampered_valid);

    KdfPolicy policy;
    KdfSelection selection;
    TEST_CHECK_STATUS(runner, evaluate_kdf_bid({1, 2}, policy, selection));
    TEST_CHECK_EQ(runner, selection.selected, static_cast<std::uint16_t>(2));

    Status downgrade = evaluate_kdf_bid({1}, policy, selection);
    TEST_CHECK(!downgrade.ok());
    TEST_CHECK_EQ(runner, downgrade.code, Error::KdfDowngrade);

    Status reorder = evaluate_kdf_bid({2, 1}, policy, selection);
    TEST_CHECK(!reorder.ok());
    TEST_CHECK_EQ(runner, reorder.code, Error::KdfBidMismatch);

    Status duplicate = evaluate_kdf_bid({1, 2, 1}, policy, selection);
    TEST_CHECK_EQ(runner, duplicate.code, Error::DuplicateKdf);

    KdfPolicy legacy_policy;
    legacy_policy.canonical_bid = {1};
    legacy_policy.supported_kdfs = {1};
    legacy_policy.required_selected_kdf = 1;
    legacy_policy.selection_mode = KdfSelectionMode::FirstOrderedPreference;
    KdfSelection legacy_selection;
    TEST_CHECK_STATUS(runner, evaluate_kdf_bid({1}, legacy_policy, legacy_selection));
    TEST_CHECK_EQ(runner, legacy_selection.selected, static_cast<std::uint16_t>(1));

    TEST_CHECK_EQ(runner, verify_network_name(ByteView{as_bytes("OTHER")}, "WLAN").code,
                  Error::InvalidKdfInput);
    TEST_CHECK_STATUS(runner, verify_network_name(ByteView{as_bytes("WLAN")}, "WLAN"));
}

}  // namespace eapaka_test
