#include "test_framework.hpp"

#include "isa100/isa100.hpp"

using namespace isa100;
using namespace isa100_test;

namespace {

constexpr std::uint64_t kPeerEui = 0x0200000000000001ULL;
constexpr std::uint16_t kPeerShort = 0x1234;
constexpr std::uint16_t kPeerSubnet = 0x000A;

Bytes text_payload(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

NonceContext make_context(std::uint64_t asn, Layer layer = Layer::DataLink,
                          std::uint16_t short_addr = kPeerShort,
                          std::uint16_t subnet = kPeerSubnet,
                          std::uint32_t time_counter = 0) {
    NonceContext context;
    context.layer = layer;
    context.eui64 = u64_to_eui64(kPeerEui);
    context.source_short = short_addr;
    context.subnet_id = subnet;
    context.asn = asn;
    context.time_counter = time_counter;
    return context;
}

struct Fixture {
    SecurityPolicy policy;
    FrameEngine engine{policy};
    KeyCredential join_key =
        KeyCredential::join_key(1, hex16("101112131415161718191a1b1c1d1e1f"), "device-join");
    KeyCredential master_key =
        KeyCredential::master_key(2, hex16("202122232425262728292a2b2c2d2e2f"), "network-master");
    KeyCredential session_key =
        KeyCredential::session_key(3, hex16("303132333435363738393a3b3c3d3e3f"), "peer-session");

    Fixture() {
        engine.key_store().add(join_key);
        engine.key_store().add(master_key);
        engine.key_store().add(session_key);
        PeerContract peer(kPeerEui, kPeerShort, kPeerSubnet, 64, 512);
        peer.bound_key_index = 3;
        peer.min_mic_bits = 32;
        engine.peer_registry().upsert(std::move(peer));
    }
};

Result<SealWireResult> seal_frame(Fixture& fixture, FrameClass frame_class,
                                  SecurityLevel level, const KeyCredential& key,
                                  const NonceContext& context, const Bytes& payload,
                                  KeyIdMode key_mode = KeyIdMode::KeyIndex) {
    SealWireRequest request;
    request.layer = context.layer;
    request.frame_class = frame_class;
    request.identity = context;
    request.level = level;
    request.key = key;
    request.key_mode = key_mode;
    request.payload = ByteSpan(payload);
    return fixture.engine.seal_wire(request);
}

// Build a control frame with arbitrary key material and Security Control,
// bypassing the engine's seal-time role policy (simulates an attacker who
// possesses a low-privilege key).
Bytes forge_control_frame(const std::array<Byte, kAes128KeyBytes>& key,
                          std::uint8_t key_index, SecurityLevel level,
                          const NonceContext& context, const Bytes& payload) {
    AuxSecurityHeader ash;
    ash.level = level;
    ash.key_mode = KeyIdMode::KeyIndex;
    ash.key_index = key_index;
    ash.control_raw = make_security_control(ash.level, ash.key_mode);
    Bytes ash_bytes;
    if (!ash.encode_into(ash_bytes).ok()) return {};

    Bytes header = wire::build_core_header(context, FrameClass::ControlCommand);
    header.insert(header.end(), ash_bytes.begin(), ash_bytes.end());

    const std::size_t mic_len = security_level_info(level).mic_bytes;
    put_be16(header.data(), static_cast<std::uint16_t>(header.size() + payload.size() + mic_len));

    const std::array<Byte, kNonceBytes> nonce = build_nonce(context);
    const CcmStarParams params{key, nonce, ByteSpan(header), mic_len,
                               security_level_info(level).encrypts_payload};
    Result<Bytes> protected_with_mic = ccm_star_seal(params, ByteSpan(payload));
    if (!protected_with_mic.ok()) return {};

    Bytes frame = std::move(header);
    frame.insert(frame.end(), protected_with_mic.value().begin(),
                 protected_with_mic.value().end());
    return frame;
}

} // namespace

TEST_CASE(engine_roundtrip_supports_all_mic_tiers_and_combinations) {
    Fixture fixture;
    const Bytes payload = text_payload("temperature=21.5;pressure=1.02");
    const SecurityLevel levels[] = {
        SecurityLevel::Mic32, SecurityLevel::Mic64, SecurityLevel::Mic128,
        SecurityLevel::EncMic32, SecurityLevel::EncMic64, SecurityLevel::EncMic128,
    };

    std::uint64_t asn = 100;
    for (SecurityLevel level : levels) {
        const NonceContext context = make_context(asn++);
        Result<SealWireResult> sealed =
            seal_frame(fixture, FrameClass::SessionData, level, fixture.session_key, context, payload);
        CHECK_STATUS_OK(sealed.status());
        if (!sealed.ok()) continue;

        CHECK_EQ(sealed.value().nonce, build_nonce(context));
        Result<OpenWireResult> opened = fixture.engine.open_wire(ByteSpan(sealed.value().frame));
        CHECK_STATUS_OK(opened.status());
        if (!opened.ok()) continue;

        CHECK_EQ(opened.value().payload, payload);
        CHECK_EQ(static_cast<int>(opened.value().security_header.level), static_cast<int>(level));
        CHECK_EQ(opened.value().frame_class, FrameClass::SessionData);
        CHECK_EQ(opened.value().layer, Layer::DataLink);
        CHECK(opened.value().key != nullptr);
        CHECK(opened.value().key->role == KeyRole::Session);
    }
}

TEST_CASE(engine_control_command_requires_mic128_encryption) {
    Fixture fixture;
    const Bytes valve = text_payload("VALVE_ID=7;POSITION=75;CMD=OPEN");

    Result<SealWireResult> weak_mic64 = seal_frame(
        fixture, FrameClass::ControlCommand, SecurityLevel::EncMic64,
        fixture.session_key, make_context(200), valve);
    CHECK_ERROR_CODE(weak_mic64, ErrorCode::MicLengthDowngrade);

    Result<SealWireResult> mic128_plaintext = seal_frame(
        fixture, FrameClass::ControlCommand, SecurityLevel::Mic128,
        fixture.session_key, make_context(201), valve);
    CHECK_ERROR_CODE(mic128_plaintext, ErrorCode::PolicyViolation);

    Result<SealWireResult> mic32 = seal_frame(
        fixture, FrameClass::ControlCommand, SecurityLevel::EncMic32,
        fixture.session_key, make_context(202), valve);
    CHECK_ERROR_CODE(mic32, ErrorCode::MicLengthDowngrade);

    Result<SealWireResult> strong = seal_frame(
        fixture, FrameClass::ControlCommand, SecurityLevel::EncMic128,
        fixture.session_key, make_context(203), valve);
    CHECK_STATUS_OK(strong.status());
    if (strong.ok()) {
        Result<OpenWireResult> opened = fixture.engine.open_wire(ByteSpan(strong.value().frame));
        CHECK_STATUS_OK(opened.status());
        if (opened.ok()) CHECK_EQ(opened.value().payload, valve);
    }
}

TEST_CASE(engine_key_roles_are_isolated) {
    Fixture fixture;
    const Bytes join_payload = text_payload("JOIN_REQUEST;device=field-sensor-01");
    const Bytes key_mgmt_payload = text_payload("KEY_DISTRIBUTION;session-index=3");
    const Bytes valve_payload = text_payload("VALVE_ID=9;POSITION=100;CMD=CLOSE");

    // Join Key protects join frames only.
    Result<SealWireResult> join_frame = seal_frame(
        fixture, FrameClass::JoinRequest, SecurityLevel::EncMic32,
        fixture.join_key, make_context(300), join_payload);
    CHECK_STATUS_OK(join_frame.status());
    if (join_frame.ok()) {
        Result<OpenWireResult> opened = fixture.engine.open_wire(ByteSpan(join_frame.value().frame));
        CHECK_STATUS_OK(opened.status());
        if (opened.ok()) {
            CHECK_EQ(opened.value().frame_class, FrameClass::JoinRequest);
            CHECK(opened.value().key->role == KeyRole::Join);
            CHECK_EQ(opened.value().payload, join_payload);
        }
    }

    // Master Key protects key management only.
    Result<SealWireResult> mgmt_frame = seal_frame(
        fixture, FrameClass::KeyManagement, SecurityLevel::EncMic64,
        fixture.master_key, make_context(301), key_mgmt_payload);
    CHECK_STATUS_OK(mgmt_frame.status());
    if (mgmt_frame.ok()) {
        Result<OpenWireResult> opened = fixture.engine.open_wire(ByteSpan(mgmt_frame.value().frame));
        CHECK_STATUS_OK(opened.status());
        if (opened.ok()) CHECK(opened.value().key->role == KeyRole::Master);
    }

    // Low-privilege keys can never seal a session control frame through the engine.
    CHECK_ERROR_CODE(seal_frame(fixture, FrameClass::ControlCommand, SecurityLevel::EncMic128,
                                fixture.join_key, make_context(302), valve_payload),
                     ErrorCode::KeyRoleViolation);
    CHECK_ERROR_CODE(seal_frame(fixture, FrameClass::ControlCommand, SecurityLevel::EncMic128,
                                fixture.master_key, make_context(303), valve_payload),
                     ErrorCode::KeyRoleViolation);
    CHECK_ERROR_CODE(seal_frame(fixture, FrameClass::SessionData, SecurityLevel::EncMic128,
                                fixture.join_key, make_context(304), join_payload),
                     ErrorCode::KeyRoleViolation);
}

TEST_CASE(engine_join_key_forgery_of_control_frame_is_rejected) {
    Fixture fixture;
    const Bytes valve = text_payload("VALVE_ID=7;POSITION=0;CMD=CLOSE");

    // Attacker holds the device Join Key (Key Index 1) and crafts a control
    // frame whose Security Control advertises Key Index 1.
    const Bytes forged_with_join =
        forge_control_frame(fixture.join_key.key, /*key_index=*/1,
                            SecurityLevel::EncMic128, make_context(400), valve);
    CHECK(!forged_with_join.empty());
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(forged_with_join)),
                     ErrorCode::KeyRoleViolation);

    // Attacker sets the Session Key Index (3) but signs with the Join Key:
    // role lookup succeeds, then MIC verification fails under the Session Key.
    const Bytes wrong_key_signature =
        forge_control_frame(fixture.join_key.key, /*key_index=*/3,
                            SecurityLevel::EncMic128, make_context(401), valve);
    CHECK(!wrong_key_signature.empty());
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(wrong_key_signature)),
                     ErrorCode::MicInvalid);

    // A frame signed by the Master Key advertising its own index is also
    // rejected for a control command.
    const Bytes master_forgery =
        forge_control_frame(fixture.master_key.key, /*key_index=*/2,
                            SecurityLevel::EncMic128, make_context(402), valve);
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(master_forgery)),
                     ErrorCode::KeyRoleViolation);
}

TEST_CASE(engine_replay_window_and_nonce_cache_block_replays) {
    Fixture fixture;
    const Bytes telemetry = text_payload("sensor=tt-1;value=42");

    Result<SealWireResult> first = seal_frame(
        fixture, FrameClass::SessionData, SecurityLevel::EncMic64,
        fixture.session_key, make_context(1000), telemetry);
    CHECK_STATUS_OK(first.status());

    Result<OpenWireResult> first_open = fixture.engine.open_wire(ByteSpan(first.value().frame));
    CHECK_STATUS_OK(first_open.status());

    // Identical retransmission hits the exact-nonce cache.
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(first.value().frame)), ErrorCode::NonceReuse);

    // Captured frame with an ASN far behind the 64-deep window is rejected by
    // the sliding window as too old.
    Result<SealWireResult> ancient = seal_frame(
        fixture, FrameClass::SessionData, SecurityLevel::EncMic64,
        fixture.session_key, make_context(900), telemetry);
    CHECK_STATUS_OK(ancient.status());
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(ancient.value().frame)),
                     ErrorCode::ReplayDetected);

    // A genuinely late but in-window ASN is accepted (out-of-order delivery).
    Result<SealWireResult> late = seal_frame(
        fixture, FrameClass::SessionData, SecurityLevel::EncMic64,
        fixture.session_key, make_context(999), telemetry);
    CHECK_STATUS_OK(late.status());
    Result<OpenWireResult> late_open =
        fixture.engine.open_wire(ByteSpan(late.value().frame));
    CHECK_STATUS_OK(late_open.status());
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(late.value().frame)), ErrorCode::NonceReuse);

    // Same Nonce reused for two different messages/classes is Nonce reuse.
    Result<SealWireResult> reuse_a = seal_frame(
        fixture, FrameClass::SessionData, SecurityLevel::EncMic64,
        fixture.session_key, make_context(2000), text_payload("message-A"));
    Result<SealWireResult> reuse_b = seal_frame(
        fixture, FrameClass::ControlCommand, SecurityLevel::EncMic128,
        fixture.session_key, make_context(2000), text_payload("VALVE=OPEN"));
    CHECK_STATUS_OK(reuse_a.status());
    CHECK_STATUS_OK(reuse_b.status());
    CHECK_EQ(reuse_a.value().nonce, reuse_b.value().nonce);
    Result<OpenWireResult> reuse_a_open =
        fixture.engine.open_wire(ByteSpan(reuse_a.value().frame));
    CHECK_STATUS_OK(reuse_a_open.status());
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(reuse_b.value().frame)),
                     ErrorCode::NonceReuse);
}

TEST_CASE(engine_blocks_cross_subnet_and_short_address_injection) {
    Fixture fixture;
    const Bytes payload = text_payload("routed=other-subnet");

    NonceContext cross_subnet = make_context(3000, Layer::DataLink, kPeerShort, 0x000B);
    Result<SealWireResult> cross = seal_frame(
        fixture, FrameClass::SessionData, SecurityLevel::EncMic64,
        fixture.session_key, cross_subnet, payload);
    CHECK_STATUS_OK(cross.status());
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(cross.value().frame)),
                     ErrorCode::CrossSubnetInjection);

    NonceContext wrong_short = make_context(3001, Layer::DataLink, 0x9999, kPeerSubnet);
    Result<SealWireResult> wrong_address = seal_frame(
        fixture, FrameClass::SessionData, SecurityLevel::EncMic64,
        fixture.session_key, wrong_short, payload);
    CHECK_STATUS_OK(wrong_address.status());
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(wrong_address.value().frame)),
                     ErrorCode::ShortAddressMismatch);
}

TEST_CASE(engine_blocks_mic_length_downgrade_attacks) {
    Fixture fixture;
    const Bytes valve = text_payload("VALVE=OPEN;P=50");

    // Attacker downgrades a MIC-128 control frame's Security Control to
    // MIC-32 (and the parser then slices the shortened trailing MIC).
    Result<SealWireResult> strong = seal_frame(
        fixture, FrameClass::ControlCommand, SecurityLevel::EncMic128,
        fixture.session_key, make_context(4000), valve);
    CHECK_STATUS_OK(strong.status());
    Bytes downgraded = strong.value().frame;
    CHECK_EQ(downgraded[wire::kCoreHeaderBytes], 0x0F); // EncMic128 | KeyIndex
    downgraded[wire::kCoreHeaderBytes] = make_security_control(SecurityLevel::Mic32,
                                                               KeyIdMode::KeyIndex);
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(downgraded)),
                     ErrorCode::MicLengthDowngrade);

    // Stripping the MIC level entirely is rejected as unsupported.
    Bytes stripped = strong.value().frame;
    stripped[wire::kCoreHeaderBytes] = make_security_control(SecurityLevel::None,
                                                             KeyIdMode::KeyIndex);
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(stripped)),
                     ErrorCode::UnsupportedSecurityLevel);

    // A peer contract demanding MIC-64 rejects a downgraded MIC-32 data frame.
    FrameEngine engine;
    engine.key_store().add(KeyCredential::session_key(3, fixture.session_key.key, "s"));
    PeerContract peer(kPeerEui, kPeerShort, kPeerSubnet, 64, 512);
    peer.min_mic_bits = 64;
    engine.peer_registry().upsert(std::move(peer));

    SealWireRequest request;
    request.identity = make_context(4001);
    request.frame_class = FrameClass::SessionData;
    request.level = SecurityLevel::EncMic64;
    request.key = fixture.session_key;
    request.payload = ByteSpan(valve);
    Result<SealWireResult> peer64_frame = engine.seal_wire(request);
    CHECK_STATUS_OK(peer64_frame.status());
    Bytes peer_downgraded = peer64_frame.value().frame;
    CHECK_EQ(peer_downgraded[wire::kCoreHeaderBytes], 0x0E); // EncMic64 | KeyIndex
    peer_downgraded[wire::kCoreHeaderBytes] =
        make_security_control(SecurityLevel::Mic32, KeyIdMode::KeyIndex);
    CHECK_ERROR_CODE(engine.open_wire(ByteSpan(peer_downgraded)), ErrorCode::MicLengthDowngrade);
}

TEST_CASE(engine_blocks_trailing_plaintext_and_length_violations) {
    Fixture fixture;
    const Bytes payload = text_payload("flow=12.3");
    Result<SealWireResult> sealed = seal_frame(
        fixture, FrameClass::ControlCommand, SecurityLevel::EncMic128,
        fixture.session_key, make_context(5000), payload);
    CHECK_STATUS_OK(sealed.status());
    const Bytes& valid = sealed.value().frame;

    // Extra bytes appended after the declared frame boundary.
    Bytes trailing = valid;
    trailing.insert(trailing.end(), {0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x11, 0x22, 0x33});
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(trailing)), ErrorCode::TrailingPlaintext);

    // Attacker patches the length to absorb the smuggled bytes: framing passes
    // but the authenticator covers every protected byte.
    Bytes length_patched = trailing;
    put_be16(length_patched.data(), static_cast<std::uint16_t>(length_patched.size()));
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(length_patched)), ErrorCode::MicInvalid);

    // Truncated frame.
    Bytes truncated = valid;
    truncated.resize(valid.size() / 2);
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(truncated)), ErrorCode::TruncatedFrame);

    Bytes one_byte{0x00};
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(one_byte)), ErrorCode::TruncatedFrame);

    // Declared length below the minimum header.
    Bytes tiny_length = {0x00, 0x05};
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(tiny_length)), ErrorCode::LengthOutOfBounds);

    // Declared length beyond the policy ceiling.
    Bytes huge_length(4, 0x00);
    put_be16(huge_length.data(), 0xFFFFu);
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(huge_length)), ErrorCode::FrameTooLarge);
}

TEST_CASE(engine_tampering_any_covered_byte_fails_mic) {
    Fixture fixture;
    const Bytes payload = text_payload("SETPOINT=72.5;MODE=AUTO");
    Result<SealWireResult> sealed = seal_frame(
        fixture, FrameClass::ControlCommand, SecurityLevel::EncMic128,
        fixture.session_key, make_context(6000), payload);
    CHECK_STATUS_OK(sealed.status());

    Bytes flipped_ciphertext = sealed.value().frame;
    flipped_ciphertext[24] = static_cast<Byte>(flipped_ciphertext[24] ^ 0x01);
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(flipped_ciphertext)), ErrorCode::MicInvalid);

    Bytes flipped_mic = sealed.value().frame;
    flipped_mic.back() = static_cast<Byte>(flipped_mic.back() ^ 0x80);
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(flipped_mic)), ErrorCode::MicInvalid);

    Bytes flipped_subnet = sealed.value().frame;
    flipped_subnet[wire::kSubnetOffset] = static_cast<Byte>(flipped_subnet[wire::kSubnetOffset] ^ 0x01);
    // Subnet is checked before crypto and matches no contract after flip.
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(flipped_subnet)),
                     ErrorCode::CrossSubnetInjection);
}

TEST_CASE(engine_rejects_unknown_peer_and_bad_frame_header) {
    Fixture fixture;
    Result<SealWireResult> sealed = seal_frame(
        fixture, FrameClass::SessionData, SecurityLevel::EncMic64,
        fixture.session_key, make_context(7000), text_payload("hello"));
    CHECK_STATUS_OK(sealed.status());

    FrameEngine stranger; // no peer contracts
    CHECK_ERROR_CODE(stranger.open_wire(ByteSpan(sealed.value().frame)), ErrorCode::UnknownPeer);

    Bytes bad_version = sealed.value().frame;
    bad_version[wire::kVersionOffset] = 0x09;
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(bad_version)), ErrorCode::MalformedFrame);

    Bytes bad_layer = sealed.value().frame;
    bad_layer[wire::kMetaOffset] = 0x20; // layer nibble 2 is reserved
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(bad_layer)), ErrorCode::MalformedFrame);
}

TEST_CASE(engine_transport_layer_uses_32bit_counter_window) {
    Fixture fixture;
    const Bytes payload = text_payload("transport-end-to-end");
    const NonceContext context = make_context(0, Layer::Transport, kPeerShort, kPeerSubnet, 0x00001000u);

    Result<SealWireResult> sealed = seal_frame(
        fixture, FrameClass::SessionData, SecurityLevel::EncMic64,
        fixture.session_key, context, payload);
    CHECK_STATUS_OK(sealed.status());
    CHECK_EQ(sealed.value().nonce[8], kTransportTimingMarker);

    Result<OpenWireResult> opened = fixture.engine.open_wire(ByteSpan(sealed.value().frame));
    CHECK_STATUS_OK(opened.status());
    if (opened.ok()) {
        CHECK_EQ(opened.value().layer, Layer::Transport);
        CHECK_EQ(opened.value().payload, payload);
    }
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(sealed.value().frame)), ErrorCode::NonceReuse);

    const NonceContext old_counter =
        make_context(0, Layer::Transport, kPeerShort, kPeerSubnet, 0x00000010u);
    Result<SealWireResult> old_frame = seal_frame(
        fixture, FrameClass::SessionData, SecurityLevel::EncMic64,
        fixture.session_key, old_counter, payload);
    CHECK_STATUS_OK(old_frame.status());
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(old_frame.value().frame)),
                     ErrorCode::ReplayDetected);
}

TEST_CASE(engine_key_source_identifier_mode_roundtrip) {
    FrameEngine engine;
    KeyCredential session =
        KeyCredential::session_key(7, hex16("505152535455565758595a5b5c5d5e5f"), "source-bound");
    session.key_source = hex_decode("0200000000000001");
    engine.key_store().add(session);

    PeerContract peer(kPeerEui, kPeerShort, kPeerSubnet, 64, 512);
    peer.bound_key_index = 7;
    engine.peer_registry().upsert(std::move(peer));

    const Bytes payload = text_payload("key-source-mode");
    SealWireRequest request;
    request.identity = make_context(8000);
    request.frame_class = FrameClass::SessionData;
    request.level = SecurityLevel::EncMic128;
    request.key = session;
    request.key_mode = KeyIdMode::KeySource8Index;
    request.payload = ByteSpan(payload);

    Result<SealWireResult> sealed = engine.seal_wire(request);
    CHECK_STATUS_OK(sealed.status());
    if (!sealed.ok()) return;

    Result<OpenWireResult> opened = engine.open_wire(ByteSpan(sealed.value().frame));
    CHECK_STATUS_OK(opened.status());
    if (opened.ok()) {
        CHECK_EQ(static_cast<int>(opened.value().security_header.key_mode),
                 static_cast<int>(KeyIdMode::KeySource8Index));
        CHECK_EQ(hex_encode(opened.value().security_header.key_source), "0200000000000001");
        CHECK(opened.value().key->key == session.key);
    }
}

TEST_CASE(engine_rejects_asn_out_of_40_bits) {
    Fixture fixture;
    NonceContext bad = make_context(0);
    bad.asn = 0x10000000000ULL;
    Result<SealWireResult> result = seal_frame(
        fixture, FrameClass::SessionData, SecurityLevel::EncMic64,
        fixture.session_key, bad, text_payload("x"));
    CHECK_ERROR_CODE(result, ErrorCode::InvalidArgument);
}

TEST_CASE(engine_cross_layer_nonce_reuse_is_blocked_by_shared_cache) {
    Fixture fixture;

    // DL ASN whose 5-byte timing field is 54 AA BB CC DD, which is byte-wise
    // identical to the TL encoding marker(0x54) + counter 0xAABBCCDD.
    const NonceContext dl_context = make_context(0x54AABBCCDDULL, Layer::DataLink);
    const NonceContext tl_context =
        make_context(0, Layer::Transport, kPeerShort, kPeerSubnet, 0xAABBCCDDu);
    CHECK_EQ(build_nonce(dl_context), build_nonce(tl_context));

    Result<SealWireResult> dl_frame = seal_frame(
        fixture, FrameClass::SessionData, SecurityLevel::EncMic64,
        fixture.session_key, dl_context, text_payload("dl-frame"));
    Result<SealWireResult> tl_frame = seal_frame(
        fixture, FrameClass::SessionData, SecurityLevel::EncMic64,
        fixture.session_key, tl_context, text_payload("tl-frame"));
    CHECK_STATUS_OK(dl_frame.status());
    CHECK_STATUS_OK(tl_frame.status());

    Result<OpenWireResult> dl_open =
        fixture.engine.open_wire(ByteSpan(dl_frame.value().frame));
    CHECK_STATUS_OK(dl_open.status());
    CHECK_ERROR_CODE(fixture.engine.open_wire(ByteSpan(tl_frame.value().frame)),
                     ErrorCode::NonceReuse);
}
