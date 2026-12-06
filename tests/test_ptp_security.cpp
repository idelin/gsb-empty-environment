#include "ptp_security/ptp_security.hpp"

#include <cmath>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace ptpsec;

namespace {

int g_checks = 0;
int g_failures = 0;

void checkTrue(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "FAIL " << file << ':' << line << " CHECK(" << expression << ")\n";
    }
}

#define CHECK(condition) checkTrue(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

template <typename Actual, typename Expected>
void checkEqual(const Actual& actual, const Expected& expected, const char* expression,
                const char* expected_expression, const char* file, int line) {
    ++g_checks;
    if (static_cast<bool>(actual == expected) == false) {
        ++g_failures;
        std::cerr << "FAIL " << file << ':' << line << " " << expression << " != "
                  << expected_expression << '\n';
    }
}

#define CHECK_EQ(actual, expected) \
    checkEqual((actual), (expected), #actual, #expected, __FILE__, __LINE__)

#define CHECK_NE(actual, expected) \
    checkTrue((actual) != (expected), #actual " != " #expected, __FILE__, __LINE__)

PortIdentity masterIdentity() {
    PortIdentity identity;
    identity.clock_identity = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
    identity.port_number = 0x1234;
    return identity;
}

ByteVector testHmacKey() {
    return fromHex("000102030405060708090a0b0c0d0e0f");
}

SecurityAssociation hmacAssociation(std::uint8_t domain = 0, std::uint8_t spp = 7,
                                   std::uint32_t key_id = 1) {
    SecurityAssociation association;
    association.domain_number = domain;
    association.spp = spp;
    association.algorithm = MacAlgorithm::HmacSha256_128;
    association.icv_length = 16;
    association.keys.push_back(KeyMaterial{key_id, testHmacKey()});
    return association;
}

SecurityAssociation gmacAssociation(std::uint8_t domain = 3, std::uint8_t spp = 11,
                                    std::uint32_t key_id = 7) {
    SecurityAssociation association;
    association.domain_number = domain;
    association.spp = spp;
    association.algorithm = MacAlgorithm::Aes128Gmac;
    association.icv_length = 16;
    association.keys.push_back(
        KeyMaterial{key_id, fromHex("000102030405060708090a0b0c0d0e0f")});
    return association;
}

PtpPacketBuilder announceBuilder(std::uint8_t domain = 0, std::uint16_t sequence = 100,
                                const PortIdentity& source = masterIdentity()) {
    PtpPacketBuilder builder(static_cast<std::uint8_t>(PtpMessageType::Announce), domain,
                             sequence, source);
    builder.flagField(0x0200);
    builder.correctionField(0x123456789abcdef0LL);
    builder.controlField(0x05);
    builder.logMessageInterval(0x00);
    builder.messageBody(PtpPacketBuilder::announceBody());
    return builder;
}

PtpPacketBuilder syncBuilder(std::uint8_t domain = 3, std::uint16_t sequence = 5,
                             const PortIdentity& source = masterIdentity()) {
    PtpPacketBuilder builder(static_cast<std::uint8_t>(PtpMessageType::Sync), domain,
                             sequence, source);
    builder.flagField(0x0002);
    builder.messageBody(PtpPacketBuilder::syncBody(0x1122334455667788ULL));
    return builder;
}

void testCryptoVectors() {
    CHECK_EQ(toHex(Sha256::hash(ByteVector{})),
             std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK_EQ(toHex(Sha256::hash(fromHex("616263"))),
             std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    const ByteVector rfc_key(20, 0x0b);
    const ByteVector rfc_data = fromHex("4869205468657265"); // "Hi There"
    CHECK_EQ(toHex(hmacSha256(rfc_key, rfc_data)),
             std::string("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));
    CHECK_EQ(toHex(hmacSha256Truncated128(rfc_key, rfc_data)),
             std::string("b0344c61d8db38535ca8afceaf0bf12b"));

    const Aes128 aes(fromHex("000102030405060708090a0b0c0d0e0f"));
    std::uint8_t block[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                              0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    std::uint8_t ciphertext[16];
    aes.encryptBlock(block, ciphertext);
    CHECK_EQ(toHex(ciphertext, 16),
             std::string("69c4e0d86a7b0430d8cdb78070b4c55a"));

    const ByteVector gm_key = fromHex("000102030405060708090a0b0c0d0e0f");
    CHECK_EQ(toHex(aes128Gmac(gm_key, fromHex("000000000000000000000000"), ByteVector{})),
             std::string("7346139595c0b41e497bbde365f42d0a"));
    CHECK_EQ(toHex(aes128Gmac(gm_key, fromHex("000000000000000000000000"),
                              fromHex("00"))),
             std::string("c115fb0c54118aa103680e9b1d01952c"));
    CHECK_EQ(toHex(aes128Gmac(gm_key, fromHex("1234567890abcdef12345678"),
                              fromHex("5054502d74657374"))),
             std::string("fff00ed471842088c2a3f871897eee9a"));
    CHECK_EQ(toHex(aes128Gmac(gm_key, fromHex("aabbccddeeff001122334455"),
                              fromHex("48656c6c6f20474d4143"))),
             std::string("3306a1cc85ca9af4031a4de0a60e000c"));

    ByteVector bad_tag = fromHex("3306a1cc85ca9af4031a4de0a60e000d");
    CHECK(!verifyAes128Gmac(gm_key, fromHex("aabbccddeeff001122334455"),
                            fromHex("48656c6c6f20474d4143"), bad_tag));
    CHECK(verifyAes128Gmac(gm_key, fromHex("aabbccddeeff001122334455"),
                           fromHex("48656c6c6f20474d4143"),
                           fromHex("3306a1cc85ca9af4031a4de0a60e000c")));
}

void testHeaderAndTlvParsing() {
    PtpPacketBuilder builder = announceBuilder(0x02, 0x1234);
    const ByteVector packet = builder.build();
    CHECK_EQ(packet.size(), 63U);
    CHECK_EQ(packet[0], 0x07);
    CHECK_EQ(packet[1], 0x02);
    CHECK_EQ(readBe16(packet.data() + 2), 63U);
    CHECK_EQ(packet[4], 0x02);
    CHECK_EQ(readBe16(packet.data() + 6), 0x0200U);
    CHECK_EQ(readBe64(packet.data() + 8), UINT64_C(0x123456789abcdef0));
    CHECK_EQ(readBe16(packet.data() + 28), 0x1234U);
    CHECK_EQ(readBe16(packet.data() + 30), 0x1234U);
    CHECK_EQ(packet[32], 0x05);

    ParseResult parsed = parsePtpMessage(packet);
    CHECK(parsed.ok);
    CHECK_EQ(parsed.status, Status::Ok);
    CHECK_EQ(parsed.message.header.domain_number, 0x02);
    CHECK_EQ(parsed.message.header.sequence_id, 0x1234U);
    CHECK(parsed.message.header.source_port_identity == masterIdentity());
    CHECK_EQ(parsed.message.tlv_start, 63U);
    CHECK(parsed.message.tlvs.empty());

    PtpPacketBuilder with_tlv = syncBuilder();
    with_tlv.addTlv(0x0001, fromHex("010203"));
    const ByteVector tlv_packet = with_tlv.build();
    ParseResult tlv_parsed = parsePtpMessage(tlv_packet);
    CHECK(tlv_parsed.ok);
    CHECK_EQ(tlv_parsed.message.tlvs.size(), 1U);
    CHECK_EQ(tlv_parsed.message.tlvs[0].type, 0x0001U);
    CHECK_EQ(tlv_parsed.message.tlvs[0].length, 3U);
    CHECK_EQ(tlv_parsed.message.tlvs[0].offset, 44U); // 34 header + 10 Sync body.
    CHECK_EQ(toHex(tlv_parsed.message.tlvs[0].value), std::string("010203"));

    CHECK(!parsePtpMessage(ByteVector(33, 0)).ok);
    ByteVector bad_version = packet;
    bad_version[1] = 3;
    CHECK_EQ(parsePtpMessage(bad_version).status, Status::UnsupportedVersion);

    ByteVector truncated_chain = announceBuilder().build();
    truncated_chain.insert(truncated_chain.end(), {0x00, 0x08, 0x00, 0x20});
    writeBe16(truncated_chain.data() + 2, static_cast<std::uint16_t>(truncated_chain.size()));
    CHECK_EQ(parsePtpMessage(truncated_chain).status, Status::TlvChainTruncated);
}

void testAuthenticationTlvDecoding() {
    PtpSecurityEngine sender;
    CHECK(sender.keyStore().addSecurityAssociation(hmacAssociation(0, 42, 100)));
    PtpPacketBuilder builder = announceBuilder(0, 77);
    SealOptions options;
    options.spp = 42;
    options.key_id = 100;
    SealOutcome sealed = sender.sealPacket(builder, options);
    CHECK(sealed.ok);
    CHECK_EQ(sealed.status, Status::Ok);

    ParseResult parsed = parsePtpMessage(sealed.packet);
    CHECK(parsed.ok);
    CHECK_EQ(parsed.message.tlvs.size(), 1U);
    const Tlv& auth_tlv = parsed.message.tlvs.front();
    CHECK_EQ(auth_tlv.type, kAuthenticationTlvType);
    CHECK_EQ(auth_tlv.offset, 63U);
    CHECK_EQ(auth_tlv.length, 22U); // SPP + indicator + KeyID + 16-byte ICV.

    AuthDecodeResult decoded = decodeAuthenticationTlv(auth_tlv);
    CHECK(decoded.ok);
    CHECK_EQ(decoded.auth.spp, 42U);
    CHECK_EQ(decoded.auth.sec_param_indicator, 0U);
    CHECK_EQ(decoded.auth.key_id, 100U);
    CHECK_EQ(decoded.auth.icv.size(), 16U);
    CHECK_EQ(decoded.auth.covered_length, sealed.packet.size() - 16U);

    const ByteVector disclosed = fromHex("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
                                         "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
    SealOptions disclosure_options;
    disclosure_options.spp = 42;
    disclosure_options.key_id = 100;
    disclosure_options.disclosed_key = disclosed;
    SealOutcome disclosure_packet = sender.sealPacket(announceBuilder(0, 78),
                                                     disclosure_options);
    CHECK(disclosure_packet.ok);
    ParseResult disclosure_parsed = parsePtpMessage(disclosure_packet.packet);
    CHECK(disclosure_parsed.ok);
    AuthDecodeResult disclosure_decoded =
        decodeAuthenticationTlv(disclosure_parsed.message.tlvs.front(), AuthLayout{16});
    CHECK(disclosure_decoded.ok);
    CHECK_EQ(disclosure_decoded.auth.sec_param_indicator,
             kAuthFlagDisclosedKeyPresent);
    CHECK_EQ(disclosure_decoded.auth.disclosed_key, disclosed);
    CHECK_EQ(disclosure_decoded.auth.icv.size(), 16U);

    PtpSecurityEngine receiver;
    CHECK(receiver.keyStore().addSecurityAssociation(hmacAssociation(0, 42, 100)));
    VerifyResult disclosure_verified = receiver.verifyImmediate(disclosure_packet.packet);
    CHECK_EQ(disclosure_verified.status, Status::Ok);
    CHECK(disclosure_verified.authenticated);
}

void testImmediateHmacAndAttacks() {
    PtpSecurityEngine sender;
    PtpSecurityEngine receiver;
    CHECK(sender.keyStore().addSecurityAssociation(hmacAssociation(0, 7, 1)));
    CHECK(receiver.keyStore().addSecurityAssociation(hmacAssociation(0, 7, 1)));

    PtpPacketBuilder builder = announceBuilder(0, 100);
    SealOutcome sealed = sender.sealPacket(builder, SealOptions{7, 1});
    CHECK(sealed.ok);

    VerifyResult first = receiver.verifyImmediate(sealed.packet);
    CHECK_EQ(first.status, Status::Ok);
    CHECK(first.authenticated);
    CHECK_EQ(first.domain_number, 0U);
    CHECK_EQ(first.spp, 7U);
    CHECK_EQ(first.key_id, 1U);
    CHECK_EQ(first.sequence_id, 100U);
    CHECK(first.source_port_identity == masterIdentity());

    VerifyResult replay = receiver.verifyImmediate(sealed.packet);
    CHECK_EQ(replay.status, Status::ReplayDetected);
    CHECK(!replay.authenticated);

    ByteVector tampered = sealed.packet;
    tampered[47] ^= 0x01; // Announce grandmasterPriority1, inside authenticated prefix.
    VerifyResult tampered_result = receiver.verifyImmediate(tampered);
    CHECK_EQ(tampered_result.status, Status::AuthenticationFailed);

    const ByteVector plain_announce = announceBuilder(0, 101).build();
    VerifyResult plain = receiver.verifyImmediate(plain_announce);
    CHECK_EQ(plain.status, Status::PlaintextMessageRejected);
    CHECK(!plain.authenticated);

    PtpSecurityEngine unknown_spp_receiver;
    CHECK(unknown_spp_receiver.keyStore().addSecurityAssociation(hmacAssociation(0, 9, 1)));
    VerifyResult unknown_spp = unknown_spp_receiver.verifyImmediate(sealed.packet);
    CHECK_EQ(unknown_spp.status, Status::UnknownSecurityAssociation);

    PtpSecurityEngine unknown_key_receiver;
    CHECK(unknown_key_receiver.keyStore().addSecurityAssociation(hmacAssociation(0, 7, 2)));
    VerifyResult unknown_key = unknown_key_receiver.verifyImmediate(
        sender.sealPacket(announceBuilder(0, 102), SealOptions{7, 1}).packet);
    CHECK_EQ(unknown_key.status, Status::UnknownKeyId);

    // ICV truncation downgrade: reduce the ICV from 16 to 8 bytes and fix framing.
    ByteVector truncated_icv = sealed.packet;
    truncated_icv.resize(sealed.packet.size() - 8);
    writeBe16(truncated_icv.data() + 2, static_cast<std::uint16_t>(truncated_icv.size()));
    writeBe16(truncated_icv.data() + 65, 14); // Auth TLV length = 6 prefix + 8 ICV.
    VerifyResult truncated_result = receiver.verifyImmediate(truncated_icv);
    CHECK_EQ(truncated_result.status, Status::IcvTruncated);

    // Domain namespace isolation: a packet built for domain 1 is not accepted by
    // a receiver whose Prong A association exists only for domain 0/SPP 7.
    PtpSecurityEngine cross_sender;
    CHECK(cross_sender.keyStore().addSecurityAssociation(hmacAssociation(1, 7, 1)));
    SealOutcome cross = cross_sender.sealPacket(announceBuilder(1, 103), SealOptions{7, 1});
    CHECK(cross.ok);
    VerifyResult cross_result = receiver.verifyImmediate(cross.packet);
    CHECK_EQ(cross_result.status, Status::UnknownSecurityAssociation);
}

void testSequenceWrap() {
    SequenceWindow window(128);
    CHECK_EQ(window.check(65535), SequenceWindow::Check::Accept);
    window.commit(65535);
    CHECK_EQ(window.check(0), SequenceWindow::Check::Accept);
    window.commit(0);
    CHECK_EQ(window.check(0), SequenceWindow::Check::Replay);
    CHECK_EQ(window.check(65535), SequenceWindow::Check::Replay);
    CHECK_EQ(window.check(1), SequenceWindow::Check::Accept);
    window.commit(1);
    CHECK_EQ(window.check(0), SequenceWindow::Check::Replay);

    SequenceWindow small(4);
    small.commit(100);
    CHECK_EQ(small.check(104), SequenceWindow::Check::Accept);
    small.commit(104);
    CHECK_EQ(small.check(100), SequenceWindow::Check::OutsideWindow);

    PtpSecurityEngine sender;
    PtpSecurityEngine receiver;
    CHECK(sender.keyStore().addSecurityAssociation(hmacAssociation(0, 7, 1)));
    CHECK(receiver.keyStore().addSecurityAssociation(hmacAssociation(0, 7, 1)));

    SealOutcome at_wrap = sender.sealPacket(announceBuilder(0, 65535), SealOptions{7, 1});
    SealOutcome after_wrap = sender.sealPacket(announceBuilder(0, 0), SealOptions{7, 1});
    CHECK(at_wrap.ok);
    CHECK(after_wrap.ok);

    CHECK_EQ(receiver.verifyImmediate(at_wrap.packet).status, Status::Ok);
    VerifyResult wrapped = receiver.verifyImmediate(after_wrap.packet);
    CHECK_EQ(wrapped.status, Status::Ok);
    CHECK(wrapped.authenticated);
    CHECK_EQ(receiver.verifyImmediate(after_wrap.packet).status, Status::ReplayDetected);
    CHECK_EQ(receiver.verifyImmediate(at_wrap.packet).status, Status::ReplayDetected);
}

void testImmediateAesGmac() {
    PtpSecurityEngine sender;
    PtpSecurityEngine receiver;
    CHECK(sender.keyStore().addSecurityAssociation(gmacAssociation()));
    CHECK(receiver.keyStore().addSecurityAssociation(gmacAssociation()));

    SealOutcome sealed = sender.sealPacket(syncBuilder(), SealOptions{11, 7});
    CHECK(sealed.ok);
    VerifyResult verified = receiver.verifyImmediate(sealed.packet);
    if (verified.status != Status::Ok) {
        std::cerr << "AES-GMAC verify reason: " << verified.reason << '\n';
    }
    CHECK_EQ(verified.status, Status::Ok);
    CHECK(verified.authenticated);

    ByteVector tampered = sealed.packet;
    tampered[40] ^= 0xFF; // Inside Sync origin timestamp body.
    CHECK_EQ(receiver.verifyImmediate(tampered).status, Status::AuthenticationFailed);

    ByteVector explicit_iv = fromHex("0102030405060708090a0b0c");
    SealOptions options{11, 7, {}, explicit_iv};
    SealOutcome explicit_seal = sender.sealPacket(syncBuilder(3, 9), options);
    CHECK(explicit_seal.ok);
    ParseResult parsed = parsePtpMessage(explicit_seal.packet);
    CHECK(parsed.ok);
    AuthDecodeResult auth = decodeAuthenticationTlv(parsed.message.tlvs.front(),
                                                    AuthLayout{16});
    CHECK(auth.ok);
    ByteVector covered(explicit_seal.packet.begin(),
                       explicit_seal.packet.begin() + static_cast<std::ptrdiff_t>(auth.auth.icv_offset));
    CHECK(verifyAes128Gmac(fromHex("000102030405060708090a0b0c0d0e0f"), explicit_iv,
                           covered, auth.auth.icv));
    VerifyResult explicit_verified =
        receiver.verifyImmediate(explicit_seal.packet, VerifyOptions{explicit_iv});
    CHECK_EQ(explicit_verified.status, Status::Ok);
    CHECK(explicit_verified.authenticated);
}

void testDelayedKeyDisclosure() {
    const ByteVector terminal_seed(32, 0x77);
    std::vector<ByteVector> chain = generateSha256KeyChain(3, terminal_seed);
    CHECK_EQ(chain.size(), 4U);
    CHECK_EQ(Sha256::hash(chain[1]), chain[0]);
    CHECK_EQ(Sha256::hash(chain[2]), chain[1]);

    PtpSecurityEngine sender;
    PtpSecurityEngine receiver;
    SecurityAssociation sender_sa = hmacAssociation(0, 20, 1);
    sender_sa.keys.clear();
    sender_sa.keys.push_back(KeyMaterial{1, chain[1]});
    CHECK(sender.keyStore().addSecurityAssociation(std::move(sender_sa)));

    SecurityAssociation receiver_sa = hmacAssociation(0, 20, 1);
    receiver_sa.keys.clear(); // Receiver only needs policy/profile before disclosure.
    CHECK(receiver.keyStore().addSecurityAssociation(std::move(receiver_sa)));
    ChainTrust trust;
    trust.anchor = chain[0];
    trust.anchor_index = 0;
    trust.maximum_depth = 16;
    trust.disclosure_delay_intervals = 1;
    receiver.setChainTrust(0, 20, trust);

    PtpPacketBuilder builder = announceBuilder(0, 5001);
    SealOutcome sealed = sender.sealPacket(builder, SealOptions{20, 1});
    CHECK(sealed.ok);

    VerifyResult pending = receiver.submitDelayed(sealed.packet, 1);
    CHECK_EQ(pending.status, Status::DelayedPending);
    CHECK(pending.pending);
    CHECK(!pending.authenticated);
    CHECK_NE(pending.ticket, 0ULL);

    std::optional<PendingInfo> info = receiver.pendingInfo(pending.ticket);
    CHECK(info.has_value());
    CHECK_EQ(info->packet_digest_snapshot, Sha256::hash(sealed.packet));
    CHECK_EQ(info->sequence_id, 5001U);

    VerifyResult duplicate_pending = receiver.submitDelayed(sealed.packet, 1);
    CHECK_EQ(duplicate_pending.status, Status::ReplayDetected);
    CHECK_EQ(receiver.pendingCount(), 1U);

    DelayedDisclosure premature{0, 20, 1, 1, chain[1], 1};
    DisclosureOutcome early = receiver.processDisclosure(premature);
    CHECK(!early.ok);
    CHECK_EQ(early.status, Status::PrematureKeyDisclosure);
    CHECK_EQ(receiver.pendingCount(), 1U);

    DelayedDisclosure wrong_chain{0, 20, 1, 1, chain[2], 2};
    DisclosureOutcome wrong = receiver.processDisclosure(wrong_chain);
    CHECK(!wrong.ok);
    CHECK_EQ(wrong.status, Status::KeyChainAnchorMismatch);
    CHECK_EQ(receiver.pendingCount(), 1U);

    DelayedDisclosure valid{0, 20, 1, 1, chain[1], 2};
    DisclosureOutcome released = receiver.processDisclosure(valid);
    CHECK(released.ok);
    CHECK_EQ(released.status, Status::Ok);
    CHECK_EQ(released.released_tickets.size(), 1U);
    CHECK_EQ(released.results.size(), 1U);
    CHECK_EQ(released.results.front().status, Status::Ok);
    CHECK(released.results.front().authenticated);

    std::optional<VerifyResult> taken = receiver.takeReleasedResult(pending.ticket);
    CHECK(taken.has_value());
    CHECK(taken->authenticated);
    CHECK(!receiver.takeReleasedResult(pending.ticket).has_value());
    CHECK_EQ(receiver.pendingCount(), 0U);

    VerifyResult replay_after_release = receiver.submitDelayed(sealed.packet, 3);
    CHECK_EQ(replay_after_release.status, Status::ReplayDetected);

    // A forged Announce cached in delayed mode is rejected when the valid chain key arrives.
    PtpPacketBuilder forged_builder = announceBuilder(0, 5002);
    SealOutcome forged_sealed = sender.sealPacket(forged_builder, SealOptions{20, 1});
    CHECK(forged_sealed.ok);
    ByteVector forged = forged_sealed.packet;
    forged[40] ^= 0x01; // Flip a header/body byte covered by the ICV.
    VerifyResult forged_pending = receiver.submitDelayed(forged, 1);
    CHECK_EQ(forged_pending.status, Status::DelayedPending);
    DisclosureOutcome forged_release = receiver.processDisclosure(valid);
    CHECK(!forged_release.ok);
    CHECK_EQ(forged_release.status, Status::AuthenticationFailed);
    CHECK_EQ(receiver.pendingCount(), 0U);
}

void testDelayedAesGmacChain() {
    const ByteVector aes_key = fromHex("000102030405060708090a0b0c0d0e0f");
    const ByteVector anchor = Sha256::hash(aes_key);

    PtpSecurityEngine sender;
    PtpSecurityEngine receiver;
    SecurityAssociation sender_sa = gmacAssociation(0, 21, 1);
    sender_sa.keys.clear();
    sender_sa.keys.push_back(KeyMaterial{1, aes_key});
    CHECK(sender.keyStore().addSecurityAssociation(std::move(sender_sa)));

    SecurityAssociation receiver_sa = gmacAssociation(0, 21, 1);
    receiver_sa.keys.clear();
    CHECK(receiver.keyStore().addSecurityAssociation(std::move(receiver_sa)));
    ChainTrust trust;
    trust.anchor = anchor;
    trust.maximum_depth = 8;
    receiver.setChainTrust(0, 21, trust);

    SealOutcome sealed = sender.sealPacket(syncBuilder(0, 8001), SealOptions{21, 1});
    CHECK(sealed.ok);
    VerifyResult pending = receiver.submitDelayed(sealed.packet, 1);
    CHECK_EQ(pending.status, Status::DelayedPending);

    DelayedDisclosure disclosure{0, 21, 1, 1, aes_key, 2};
    DisclosureOutcome outcome = receiver.processDisclosure(disclosure);
    if (!outcome.ok) {
        std::cerr << "delayed AES-GMAC disclosure failed: " << statusName(outcome.status)
                  << " " << outcome.error << '\n';
    }
    CHECK(outcome.ok);
    CHECK_EQ(outcome.results.size(), 1U);
    if (!outcome.results.empty()) {
        CHECK(outcome.results.front().authenticated);
    }
}

void testForgedAnnounceEndToEnd() {
    // The operational acceptance test: a bogus Announce with no valid Prong A
    // Auth TLV must never be released as an authenticated grandmaster advertisement.
    PtpSecurityEngine receiver;
    CHECK(receiver.keyStore().addSecurityAssociation(hmacAssociation(10, 3, 9)));

    PortIdentity rogue;
    rogue.clock_identity = {0xde, 0xad, 0xbe, 0xef, 0x00, 0x00, 0x00, 0x01};
    rogue.port_number = 1;
    PtpPacketBuilder rogue_announce(static_cast<std::uint8_t>(PtpMessageType::Announce),
                                    10, 1, rogue);
    rogue_announce.messageBody(PtpPacketBuilder::announceBody(1, 1, 0, 0x20));
    ByteVector rogue_packet = rogue_announce.build();

    VerifyResult result = receiver.verifyImmediate(rogue_packet);
    CHECK_EQ(result.status, Status::PlaintextMessageRejected);
    CHECK(!result.authenticated);

    // Adding a syntactically valid Auth TLV with an unknown SPP is also rejected.
    PtpSecurityEngine attacker;
    CHECK(attacker.keyStore().addSecurityAssociation(hmacAssociation(10, 99, 1)));
    SealOutcome fake_signed = attacker.sealPacket(
        rogue_announce, SealOptions{99, 1});
    CHECK(fake_signed.ok);
    VerifyResult fake_result = receiver.verifyImmediate(fake_signed.packet);
    CHECK_EQ(fake_result.status, Status::UnknownSecurityAssociation);
    CHECK(!fake_result.authenticated);
}

void testAuthenticationTlvEdgeCases() {
    Tlv short_auth;
    short_auth.type = kAuthenticationTlvType;
    short_auth.offset = 63;
    short_auth.length = 2;
    short_auth.value = {0x07, 0x00};
    CHECK_EQ(decodeAuthenticationTlv(short_auth).status, Status::InvalidIcvLength);

    Tlv bad_indicator;
    bad_indicator.type = kAuthenticationTlvType;
    bad_indicator.offset = 63;
    bad_indicator.length = 6;
    bad_indicator.value = {0x07, 0x80, 0x00, 0x00, 0x00, 0x01};
    CHECK_EQ(decodeAuthenticationTlv(bad_indicator).status,
             Status::UnsupportedAuthIndicator);

    ByteVector auth_value(22, 0);
    auth_value[0] = 7;
    auth_value[1] = 0;
    writeBe32(auth_value.data() + 2, 1);

    PtpPacketBuilder multiple = announceBuilder(0, 600);
    multiple.addTlv(kAuthenticationTlvType, auth_value);
    multiple.addTlv(kAuthenticationTlvType, auth_value);
    PtpSecurityEngine receiver;
    CHECK(receiver.keyStore().addSecurityAssociation(hmacAssociation(0, 7, 1)));
    VerifyResult multiple_result = receiver.verifyImmediate(multiple.build());
    CHECK_EQ(multiple_result.status, Status::MultipleAuthenticationTlvs);

    PtpPacketBuilder not_last = announceBuilder(0, 601);
    not_last.addTlv(kAuthenticationTlvType, auth_value);
    not_last.addTlv(0x0001, fromHex("01"));
    VerifyResult not_last_result = receiver.verifyImmediate(not_last.build());
    CHECK_EQ(not_last_result.status, Status::AuthenticationTlvNotLast);

    SecurityAssociation bad_aes = gmacAssociation();
    bad_aes.keys.front().secret.resize(15);
    PtpSecurityEngine configuration_engine;
    CHECK(!configuration_engine.keyStore().addSecurityAssociation(bad_aes));

    SecurityAssociation valid_aes = gmacAssociation();
    CHECK(configuration_engine.keyStore().addSecurityAssociation(valid_aes));
}

void testSyncAndFollowUpProtection() {
    PtpSecurityEngine sender;
    PtpSecurityEngine receiver;
    CHECK(sender.keyStore().addSecurityAssociation(hmacAssociation(0, 8, 1)));
    CHECK(receiver.keyStore().addSecurityAssociation(hmacAssociation(0, 8, 1)));

    PtpPacketBuilder sync(static_cast<std::uint8_t>(PtpMessageType::Sync), 0, 1,
                          masterIdentity());
    sync.messageBody(PtpPacketBuilder::syncBody(1234567890123ULL));
    SealOutcome sync_sealed = sender.sealPacket(sync, SealOptions{8, 1});
    CHECK(sync_sealed.ok);
    VerifyResult sync_result = receiver.verifyImmediate(sync_sealed.packet);
    CHECK_EQ(sync_result.status, Status::Ok);
    CHECK(sync_result.authenticated);
    CHECK_EQ(sync_result.message_type, static_cast<std::uint8_t>(PtpMessageType::Sync));

    PtpPacketBuilder follow_up(static_cast<std::uint8_t>(PtpMessageType::FollowUp), 0, 1,
                                masterIdentity());
    follow_up.messageBody(PtpPacketBuilder::followUpBody(1234567890999ULL));
    SealOutcome follow_sealed = sender.sealPacket(follow_up, SealOptions{8, 1});
    CHECK(follow_sealed.ok);
    VerifyResult follow_result = receiver.verifyImmediate(follow_sealed.packet);
    CHECK_EQ(follow_result.status, Status::Ok);
    CHECK(follow_result.authenticated);
    CHECK_EQ(follow_result.message_type,
             static_cast<std::uint8_t>(PtpMessageType::FollowUp));

    // Same sequenceId is allowed for different message types because the replay
    // key includes messageType.
    VerifyResult sync_replay = receiver.verifyImmediate(sync_sealed.packet);
    CHECK_EQ(sync_replay.status, Status::ReplayDetected);
    VerifyResult follow_replay = receiver.verifyImmediate(follow_sealed.packet);
    CHECK_EQ(follow_replay.status, Status::ReplayDetected);

    ByteVector tampered_follow = follow_sealed.packet;
    tampered_follow[34] ^= 0x01; // First byte of the Follow_Up timestamp body.
    CHECK_EQ(receiver.verifyImmediate(tampered_follow).status,
             Status::AuthenticationFailed);

    const ByteVector plain_follow = PtpPacketBuilder(
        static_cast<std::uint8_t>(PtpMessageType::FollowUp), 0, 2, masterIdentity())
        .messageBody(PtpPacketBuilder::followUpBody(0))
        .build();
    VerifyResult plain_result = receiver.verifyImmediate(plain_follow);
    CHECK_EQ(plain_result.status, Status::PlaintextMessageRejected);
}

using TestFunction = void (*)();

struct TestCase {
    const char* name;
    TestFunction function;
};

} // namespace

int main() {
    const std::vector<TestCase> tests = {
        {"crypto_known_vectors", testCryptoVectors},
        {"header_and_tlv_parsing", testHeaderAndTlvParsing},
        {"authentication_tlv_decoding", testAuthenticationTlvDecoding},
        {"immediate_hmac_and_attack_blocking", testImmediateHmacAndAttacks},
        {"sequence_65535_wrap_window", testSequenceWrap},
        {"immediate_aes_128_gmac", testImmediateAesGmac},
        {"delayed_key_disclosure_chain", testDelayedKeyDisclosure},
        {"delayed_aes_gmac_chain", testDelayedAesGmacChain},
        {"forged_announce_interception", testForgedAnnounceEndToEnd},
        {"authentication_tlv_edge_cases", testAuthenticationTlvEdgeCases},
        {"sync_follow_up_protection", testSyncAndFollowUpProtection},
    };

    for (const TestCase& test : tests) {
        std::cout << "[ RUN      ] " << test.name << '\n';
        const int before = g_failures;
        try {
            test.function();
        } catch (const std::exception& exception) {
            ++g_failures;
            std::cerr << "FAIL " << test.name << " threw exception: " << exception.what() << '\n';
        } catch (...) {
            ++g_failures;
            std::cerr << "FAIL " << test.name << " threw unknown exception\n";
        }
        if (g_failures == before) {
            std::cout << "[       OK ] " << test.name << " (" << g_checks << " total checks)\n";
        } else {
            std::cout << "[  FAILED  ] " << test.name << '\n';
        }
    }

    std::cout << "\n" << g_checks << " checks, " << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
