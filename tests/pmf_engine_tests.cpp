#include "pmf/pmf_engine.hpp"

#include <iostream>
#include <string>
#include <vector>

using namespace pmf;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                          \
        ++g_checks;                                                                               \
        if (!(condition)) {                                                                       \
            ++g_failures;                                                                         \
            std::cerr << "CHECK failed: " << #condition << " at " << __FILE__ << ':' << __LINE__ \
                      << '\n';                                                                    \
        }                                                                                         \
    } while (false)

bytes hex_decode(const std::string& text) {
    bytes result;
    result.reserve(text.size() / 2);
    for (std::size_t i = 0; i + 1 < text.size(); i += 2) {
        auto nibble = [](char character) -> int {
            if (character >= '0' && character <= '9') return character - '0';
            if (character >= 'a' && character <= 'f') return character - 'a' + 10;
            if (character >= 'A' && character <= 'F') return character - 'A' + 10;
            return -1;
        };
        const int high = nibble(text[i]);
        const int low = nibble(text[i + 1]);
        if (high < 0 || low < 0) {
            return {};
        }
        result.push_back(static_cast<byte>((high << 4) | low));
    }
    return result;
}

std::string hex_encode(const bytes& data) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(data.size() * 2);
    for (std::size_t i = 0; i < data.size(); ++i) {
        result[2 * i] = digits[data[i] >> 4];
        result[2 * i + 1] = digits[data[i] & 0x0f];
    }
    return result;
}

aes_key key_from_hex(const std::string& text) {
    const bytes decoded = hex_decode(text);
    aes_key key{};
    CHECK(decoded.size() == key.size());
    std::copy(decoded.begin(), decoded.end(), key.begin());
    return key;
}

ccm_nonce nonce_from_hex(const std::string& text) {
    const bytes decoded = hex_decode(text);
    ccm_nonce nonce{};
    CHECK(decoded.size() == nonce.size());
    std::copy(decoded.begin(), decoded.end(), nonce.begin());
    return nonce;
}

bytes concat_bytes(std::initializer_list<bytes> parts) {
    bytes result;
    std::size_t total = 0;
    for (const bytes& part : parts) total += part.size();
    result.reserve(total);
    for (const bytes& part : parts) {
        result.insert(result.end(), part.begin(), part.end());
    }
    return result;
}

bytes make_management_header(byte subtype,
                             byte control_byte1,
                             const mac_address& address1,
                             const mac_address& address2,
                             const mac_address& address3,
                             std::uint16_t sequence_control = 0) {
    bytes header(kMacHeaderSize, 0);
    header[0] = static_cast<byte>((static_cast<unsigned>(subtype) & 0x0fu) << 4);
    header[1] = control_byte1;
    write_le16(header.data() + 2, 0);
    std::copy(address1.begin(), address1.end(), header.begin() + 4);
    std::copy(address2.begin(), address2.end(), header.begin() + 10);
    std::copy(address3.begin(), address3.end(), header.begin() + 16);
    write_le16(header.data() + 22, sequence_control);
    return header;
}

void check_mac(const mac_address& actual, std::initializer_list<byte> expected) {
    CHECK(actual.size() == expected.size());
    std::size_t index = 0;
    for (byte value : expected) {
        CHECK(actual[index] == value);
        ++index;
    }
}

const mac_address kApMac{0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
const mac_address kStaMac{0x02, 0x00, 0x00, 0x00, 0x00, 0x02};
const aes_key kPtk = key_from_hex("00112233445566778899aabbccddeeff");
const aes_key kIgTk4 = key_from_hex("112233445566778899aabbccddeeff00");
const aes_key kIgTk5 = key_from_hex("2233445566778899aabbccddeeff0011");
const aes_key kWrongKey = key_from_hex("ffeeddccbbaa99887766554433221100");

void test_aes_cmac_and_ccm_vectors() {
    const aes_key aes_key_vector = key_from_hex("000102030405060708090a0b0c0d0e0f");
    const Aes128 aes(aes_key_vector);
    const byte block[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                            0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    byte encrypted[16] = {};
    aes.encrypt_block(block, encrypted);
    CHECK(hex_encode(bytes(encrypted, encrypted + 16)) ==
          "69c4e0d86a7b0430d8cdb78070b4c55a");

    const aes_key cmac_key = key_from_hex("2b7e151628aed2a6abf7158809cf4f3c");
    const bytes cmac_message =
        hex_decode("6bc1bee22e409f96e93d7e117393172a");
    const bytes cmac = aes_cmac_128(cmac_key, cmac_message);
    CHECK(hex_encode(cmac) == "070a16b46b4d4144f79bdd9dd04a287c");
    CHECK(constant_time_equal(cmac.data(), cmac.data(), cmac.size()));

    const aes_key rfc_key = key_from_hex("c0c1c2c3c4c5c6c7c8c9cacbcccdcecf");
    const ccm_nonce rfc_nonce =
        nonce_from_hex("00000003020100a0a1a2a3a4a5");
    const bytes rfc_aad = hex_decode("0001020304050607");
    const bytes rfc_plaintext =
        hex_decode("08090a0b0c0d0e0f101112131415161718191a1b1c1d1e");

    bytes ciphertext;
    bytes tag;
    CHECK(ccm_seal_128(rfc_key, rfc_nonce, rfc_aad, rfc_plaintext, ciphertext, tag));
    CHECK(hex_encode(ciphertext) ==
          "588c979a61c663d2f066d0c2c0f989806d5f6b61dac384");
    CHECK(hex_encode(tag) == "17e8d12cfdf926e0");

    bytes recovered;
    CHECK(ccm_open_128(rfc_key, rfc_nonce, rfc_aad, ciphertext, tag, recovered));
    CHECK(recovered == rfc_plaintext);

    bytes bad_tag = tag;
    bad_tag[0] ^= 0x01;
    CHECK(!ccm_open_128(rfc_key, rfc_nonce, rfc_aad, ciphertext, bad_tag, recovered));
}

void test_unicast_ccmp_management_vector() {
    const bytes header =
        hex_decode("c078ffff0200000000020200000000010200000000013412");
    const bytes body = hex_decode("0700");
    const bytes expected_frame =
        hex_decode("c078ffff0200000000020200000000010200000000013412"
                   "0100002000000000"
                   "501b"
                   "33058b4aec7b3e10");

    bytes protected_frame;
    error_code error = error_code::ok;
    CHECK(protect_unicast_management(kPtk, header, body, 1, protected_frame, error));
    CHECK(error == error_code::ok);
    CHECK(protected_frame == expected_frame);

    ccmp_header_info ccmp_info{};
    bytes decoded_body;
    CHECK(open_unicast_management(kPtk, expected_frame, decoded_body, ccmp_info, error));
    CHECK(error == error_code::ok);
    CHECK(decoded_body == body);
    CHECK(ccmp_info.packet_number == 1);
    CHECK(ccmp_info.extended_iv);
    CHECK(ccmp_info.key_index == 0);

    bytes tampered_cipher = expected_frame;
    tampered_cipher[kMacHeaderSize + kCcmpHeaderSize] ^= 0x01;
    CHECK(!open_unicast_management(kPtk, tampered_cipher, decoded_body, ccmp_info, error));
    CHECK(error == error_code::ccm_authentication_failed);

    bytes tampered_mic = expected_frame;
    tampered_mic[tampered_mic.size() - 1] ^= 0x80;
    CHECK(!open_unicast_management(kPtk, tampered_mic, decoded_body, ccmp_info, error));
    CHECK(error == error_code::ccm_authentication_failed);

    bytes missing_extiv = expected_frame;
    missing_extiv[kMacHeaderSize + 3] = 0x00;
    CHECK(!open_unicast_management(kPtk, missing_extiv, decoded_body, ccmp_info, error));
    CHECK(error == error_code::ext_iv_missing);

    bytes truncated = bytes(expected_frame.begin(), expected_frame.begin() + 30);
    CHECK(!open_unicast_management(kPtk, truncated, decoded_body, ccmp_info, error));
    CHECK(error == error_code::malformed_frame);

    CHECK(!protect_unicast_management(kPtk, header, body, kMax48BitSequence + 1,
                                     protected_frame, error));
    CHECK(error == error_code::sequence_exhausted);
    CHECK(!protect_unicast_management(kPtk, header, body, kMax48BitSequence,
                                     protected_frame, error));
    CHECK(error == error_code::sequence_exhausted);
}

const bytes broadcast_header =
    hex_decode("c038ffffffffffffffff0200000000010200000000013412");
const bytes broadcast_body = hex_decode("0700");
const bytes expected_broadcast_frame =
    hex_decode("c038ffffffffffffffff0200000000010200000000013412"
               "0700"
               "4c100400010000000000458f065eb436f56f");

void test_bip_mmie_vector_and_malformed_elements() {
    bytes frame;
    error_code error = error_code::ok;
    CHECK(protect_broadcast_management(kIgTk4, 4, 1, broadcast_header, broadcast_body,
                                       frame, error));
    CHECK(error == error_code::ok);
    CHECK(frame == expected_broadcast_frame);

    mmie_info mmie{};
    CHECK(parse_mmie_frame(expected_broadcast_frame, mmie, error));
    CHECK(error == error_code::ok);
    CHECK(mmie.offset == expected_broadcast_frame.size() - kMmieSize);
    CHECK(mmie.key_id == 4);
    CHECK(mmie.ipn == 1);
    CHECK(hex_encode(bytes(mmie.mic.begin(), mmie.mic.end())) ==
          "458f065eb436f56f");

    truncated_mic calculated_mic{};
    CHECK(compute_bip_mic(kIgTk4, expected_broadcast_frame, mmie.offset, calculated_mic));
    CHECK(constant_time_equal(calculated_mic.data(), mmie.mic.data(), kCcmpMicSize));

    bytes bad_length = expected_broadcast_frame;
    bad_length[bad_length.size() - kMmieSize + 1] = 15;
    CHECK(!parse_mmie_frame(bad_length, mmie, error));
    CHECK(error == error_code::bad_mmie_length);

    bytes trailing_byte = expected_broadcast_frame;
    trailing_byte.push_back(0x00);
    CHECK(!parse_mmie_frame(trailing_byte, mmie, error));
    CHECK(error == error_code::mmie_not_at_tail);

    const bytes mmie_element(expected_broadcast_frame.begin() + 26,
                            expected_broadcast_frame.end());
    bytes duplicate_mmie_frame = concat_bytes({
        bytes(expected_broadcast_frame.begin(), expected_broadcast_frame.begin() + 26),
        mmie_element,
        mmie_element,
    });
    CHECK(!parse_mmie_frame(duplicate_mmie_frame, mmie, error));
    CHECK(error == error_code::duplicate_mmie);

    bytes truncated_mmie(expected_broadcast_frame.begin(),
                        expected_broadcast_frame.end() - 1);
    CHECK(!parse_mmie_frame(truncated_mmie, mmie, error));

    bytes bad_key_frame;
    CHECK(!protect_broadcast_management(kIgTk4, 6, 1, broadcast_header, broadcast_body,
                                        bad_key_frame, error));
    CHECK(error == error_code::invalid_igtk_key_id);
}

void test_sa_query_request_response_flow() {
    auto deterministic_random = []() -> std::uint16_t { return 0x1234; };
    pmf_session session(kStaMac, kApMac, kPtk, deterministic_random, sa_query_config{1000});

    const bytes forged_deauth = concat_bytes({
        make_management_header(12, 0x00, kApMac, kStaMac, kApMac, 0x1234),
        bytes{0x07, 0x00},
    });

    const std::uint64_t start_time = 1000;
    frame_result started = session.handle_frame(forged_deauth, start_time);
    CHECK(started.status == error_code::ok);
    CHECK(started.action == disposition::sa_query_started);
    CHECK(session.state() == association_state::sa_query_pending);
    CHECK(session.has_pending_sa_query());
    CHECK(session.pending_transaction_id() == 0x1234);
    CHECK(started.transaction_id == 0x1234);
    CHECK(started.outbound.size() == kMacHeaderSize + kCcmpHeaderSize + 4 + kCcmpMicSize);

    CHECK(started.outbound[0] == 0xd0);
    CHECK((started.outbound[1] & 0x40u) != 0);
    check_mac(mac_address{started.outbound[4], started.outbound[5], started.outbound[6],
                          started.outbound[7], started.outbound[8], started.outbound[9]},
              {0x02, 0x00, 0x00, 0x00, 0x00, 0x02});
    check_mac(mac_address{started.outbound[10], started.outbound[11], started.outbound[12],
                          started.outbound[13], started.outbound[14], started.outbound[15]},
              {0x02, 0x00, 0x00, 0x00, 0x00, 0x01});
    check_mac(mac_address{started.outbound[16], started.outbound[17], started.outbound[18],
                          started.outbound[19], started.outbound[20], started.outbound[21]},
              {0x02, 0x00, 0x00, 0x00, 0x00, 0x01});
    CHECK((started.outbound[kMacHeaderSize + 3] & 0x20u) != 0);
    CHECK(started.outbound[kMacHeaderSize] == 0x01);

    ccmp_header_info request_info{};
    bytes request_body;
    error_code error = error_code::ok;
    CHECK(open_unicast_management(kPtk, started.outbound, request_body, request_info, error));
    CHECK(request_body == bytes({0x08, 0x00, 0x34, 0x12}));

    frame_result early_poll = session.poll(start_time + 999);
    CHECK(early_poll.action != disposition::timeout_release_required);
    CHECK(session.state() == association_state::sa_query_pending);

    bytes encrypted_wrong_response;
    CHECK(protect_unicast_management(kPtk,
                                     make_management_header(13, 0x00, kApMac, kStaMac, kApMac),
                                     pmf_session::sa_query_response_body(0x9999), 1,
                                     encrypted_wrong_response, error));
    frame_result wrong_result = session.handle_frame(encrypted_wrong_response, start_time + 100);
    CHECK(wrong_result.status == error_code::sa_query_transaction_mismatch);
    CHECK(wrong_result.action == disposition::sa_query_response_mismatch);
    CHECK(session.has_pending_sa_query());

    const bytes correct_response_header =
        make_management_header(13, 0x00, kApMac, kStaMac, kApMac);
    bytes encrypted_correct_response;
    CHECK(protect_unicast_management(
        kPtk, correct_response_header, pmf_session::sa_query_response_body(0x1234), 2,
        encrypted_correct_response, error));
    frame_result matched = session.handle_frame(encrypted_correct_response, start_time + 500);
    CHECK(matched.status == error_code::ok);
    CHECK(matched.action == disposition::sa_query_response_matched);
    CHECK(session.state() == association_state::pmf_active);
    CHECK(!session.has_pending_sa_query());

    frame_result after_deadline_poll = session.poll(start_time + 5000);
    CHECK(after_deadline_poll.action == disposition::ignored);
    CHECK(session.state() == association_state::pmf_active);

    frame_result second_forgery = session.handle_frame(forged_deauth, start_time + 6000);
    CHECK(second_forgery.action == disposition::sa_query_started);
    CHECK(second_forgery.transaction_id == 0x1234);
    CHECK(second_forgery.outbound[kMacHeaderSize] == 0x02);
    CHECK(session.transmit_pn() == 3);
}

void test_sa_query_timeout_and_plaintext_response_rejected() {
    pmf_session timeout_session(kStaMac, kApMac, kPtk,
                                [] { return 0xabcd; }, sa_query_config{50});
    const bytes forged_deauth = concat_bytes({
        make_management_header(12, 0x00, kApMac, kStaMac, kApMac),
        bytes{0x07, 0x00},
    });

    frame_result started = timeout_session.handle_frame(forged_deauth, 0);
    CHECK(started.action == disposition::sa_query_started);
    CHECK(started.transaction_id == 0xabcd);

    CHECK(timeout_session.poll(49).action != disposition::timeout_release_required);
    frame_result timed_out = timeout_session.poll(50);
    CHECK(timed_out.status == error_code::ok);
    CHECK(timed_out.action == disposition::timeout_release_required);
    CHECK(timeout_session.state() == association_state::release_pending);
    timeout_session.confirm_release();
    CHECK(timeout_session.state() == association_state::released);

    pmf_session plain_response_session(kStaMac, kApMac, kPtk,
                                      [] { return 0x4321; }, sa_query_config{100});
    CHECK(plain_response_session.handle_frame(forged_deauth, 0).action ==
          disposition::sa_query_started);
    const bytes plain_response = concat_bytes({
        make_management_header(13, 0x00, kApMac, kStaMac, kApMac),
        pmf_session::sa_query_response_body(0x4321),
    });
    frame_result plain_result = plain_response_session.handle_frame(plain_response, 10);
    CHECK(plain_result.action == disposition::ignored);
    CHECK(plain_response_session.has_pending_sa_query());
    CHECK(plain_response_session.poll(100).action ==
          disposition::timeout_release_required);
}

void test_plaintext_association_request_triggers_query() {
    pmf_session session(kStaMac, kApMac, kPtk, [] { return 0x2222; },
                        sa_query_config{1000});
    const bytes association_request = concat_bytes({
        make_management_header(0, 0x00, kApMac, kStaMac, kApMac),
        bytes{0x00, 0x11, 0x00, 0x0a},
    });
    frame_result result = session.handle_frame(association_request, 0);
    CHECK(result.action == disposition::sa_query_started);
    CHECK(result.transaction_id == 0x2222);
    CHECK(session.state() == association_state::sa_query_pending);
}

void test_igtk_dual_slots_rotation_and_replay() {
    igtk_store store;
    CHECK(store.install(3, kIgTk4) == error_code::invalid_igtk_key_id);
    CHECK(store.install(6, kIgTk4) == error_code::invalid_igtk_key_id);
    CHECK(store.install(4, kIgTk4) == error_code::ok);
    CHECK(store.install(5, kIgTk5) == error_code::ok);

    bytes frame4;
    CHECK(store.protect_next(4, broadcast_header, broadcast_body, frame4) == error_code::ok);
    CHECK(frame4 == expected_broadcast_frame);

    std::uint64_t accepted_ipn = 0;
    bytes verified_body;
    CHECK(store.verify(frame4, accepted_ipn, &verified_body) == error_code::ok);
    CHECK(accepted_ipn == 1);
    CHECK(verified_body == broadcast_body);
    CHECK(store.verify(frame4, accepted_ipn, &verified_body) == error_code::replay_sequence);

    bytes frame5;
    CHECK(store.protect_next(5, broadcast_header, broadcast_body, frame5) == error_code::ok);
    CHECK(frame5 != frame4);
    CHECK(store.verify(frame5, accepted_ipn, &verified_body) == error_code::ok);
    CHECK(accepted_ipn == 1);
    CHECK(store.verify(frame5, accepted_ipn, &verified_body) == error_code::replay_sequence);
    CHECK(store.last_accepted_ipn(4) == 1);
    CHECK(store.last_accepted_ipn(5) == 1);

    CHECK(store.retire(4) == error_code::ok);
    CHECK(store.verify(frame4, accepted_ipn) == error_code::igtk_slot_retired);
    CHECK(store.protect_next(4, broadcast_header, broadcast_body, frame4) ==
          error_code::igtk_slot_retired);

    igtk_store empty_store;
    CHECK(empty_store.verify(frame4, accepted_ipn) == error_code::igtk_slot_missing);

    igtk_store rotation_store;
    CHECK(rotation_store.install(4, kIgTk4) == error_code::ok);
    CHECK(rotation_store.rotate(5, kIgTk5) == error_code::ok);
    CHECK(rotation_store.retired(4));
    CHECK(rotation_store.installed(5));

    bytes old_slot_frame;
    error_code error = error_code::ok;
    CHECK(protect_broadcast_management(kIgTk4, 4, 1, broadcast_header, broadcast_body,
                                       old_slot_frame, error));
    CHECK(rotation_store.verify(old_slot_frame, accepted_ipn) ==
          error_code::igtk_slot_retired);

    bytes new_slot_frame;
    CHECK(rotation_store.protect_next(5, broadcast_header, broadcast_body, new_slot_frame) ==
          error_code::ok);
    CHECK(rotation_store.verify(new_slot_frame, accepted_ipn) == error_code::ok);
}

void test_sequence_number_authentication_precedes_update() {
    igtk_store store;
    CHECK(store.install(4, kIgTk4) == error_code::ok);

    bytes valid_ipn1;
    error_code error = error_code::ok;
    CHECK(protect_broadcast_management(kIgTk4, 4, 1, broadcast_header, broadcast_body,
                                       valid_ipn1, error));
    std::uint64_t accepted_ipn = 0;
    CHECK(store.verify(valid_ipn1, accepted_ipn) == error_code::ok);
    CHECK(accepted_ipn == 1);

    bytes forged_high_ipn;
    CHECK(protect_broadcast_management(kWrongKey, 4, kMax48BitSequence - 1, broadcast_header,
                                       broadcast_body, forged_high_ipn, error));
    CHECK(store.verify(forged_high_ipn, accepted_ipn) ==
          error_code::bip_authentication_failed);
    CHECK(store.last_accepted_ipn(4) == 1);

    bytes valid_ipn2;
    CHECK(protect_broadcast_management(kIgTk4, 4, 2, broadcast_header, broadcast_body,
                                       valid_ipn2, error));
    CHECK(store.verify(valid_ipn2, accepted_ipn) == error_code::ok);
    CHECK(accepted_ipn == 2);

    pmf_session session(kStaMac, kApMac, kPtk, [] { return 1; }, sa_query_config{1000});
    const bytes deauth_header = make_management_header(12, 0x00, kApMac, kStaMac, kApMac);
    const bytes deauth_body = bytes{0x07, 0x00};

    bytes valid_pn1;
    CHECK(protect_unicast_management(kPtk, deauth_header, deauth_body, 1, valid_pn1, error));
    frame_result accepted_deauth = session.handle_frame(valid_pn1, 0);
    CHECK(accepted_deauth.status == error_code::ok);
    CHECK(accepted_deauth.action == disposition::authenticated_teardown);
    CHECK(session.last_accepted_pn() == 1);

    bytes forged_high_pn;
    CHECK(protect_unicast_management(kWrongKey, deauth_header, deauth_body,
                                    kMax48BitSequence - 1, forged_high_pn, error));
    frame_result forged_result = session.handle_frame(forged_high_pn, 1);
    CHECK(forged_result.status == error_code::ccm_authentication_failed);
    CHECK(session.last_accepted_pn() == 1);

    bytes valid_pn2;
    CHECK(protect_unicast_management(kPtk, deauth_header, deauth_body, 2, valid_pn2, error));
    CHECK(session.handle_frame(valid_pn2, 2).status == error_code::ok);
    frame_result replay = session.handle_frame(valid_pn2, 3);
    CHECK(replay.status == error_code::replay_sequence);
    CHECK(session.last_accepted_pn() == 2);

    session.set_transmit_pn(kMax48BitSequence);
    const bytes plaintext_deauth = concat_bytes({deauth_header, deauth_body});
    frame_result exhausted = session.handle_frame(plaintext_deauth, 4);
    CHECK(exhausted.status == error_code::sequence_exhausted);
    CHECK(exhausted.outbound.empty());
    CHECK(session.state() == association_state::pmf_active);
}

} // namespace

int main() {
    test_aes_cmac_and_ccm_vectors();
    test_unicast_ccmp_management_vector();
    test_bip_mmie_vector_and_malformed_elements();
    test_sa_query_request_response_flow();
    test_sa_query_timeout_and_plaintext_response_rejected();
    test_plaintext_association_request_triggers_query();
    test_igtk_dual_slots_rotation_and_replay();
    test_sequence_number_authentication_precedes_update();

    std::cout << "pmf_engine tests: " << g_checks << " checks, " << g_failures
              << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
