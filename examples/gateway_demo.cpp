// Gateway embedding demo for the ISA100.11a security frame engine.
// Runs a realistic valve-control exchange and replays the attacker scenarios
// from the task brief. Exits non-zero if any expected block is not observed.

#include "isa100/isa100.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace isa100;

namespace {

int g_failures = 0;

std::array<Byte, 16> hex_key(const std::string& hex) {
    std::array<Byte, 16> key{};
    for (std::size_t i = 0; i < 16; ++i) {
        auto nibble = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            return c - 'A' + 10;
        };
        key[i] = static_cast<Byte>((nibble(hex[2 * i]) << 4) | nibble(hex[2 * i + 1]));
    }
    return key;
}

std::string hex_string(const std::array<Byte, kNonceBytes>& value) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.resize(kNonceBytes * 2);
    for (std::size_t i = 0; i < kNonceBytes; ++i) {
        out[2 * i] = digits[value[i] >> 4];
        out[2 * i + 1] = digits[value[i] & 0x0F];
    }
    return out;
}

Bytes text_bytes(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

NonceContext peer_context(std::uint64_t asn, std::uint16_t subnet = 0x000A,
                         std::uint16_t short_addr = 0x1234) {
    NonceContext context;
    context.layer = Layer::DataLink;
    context.eui64 = u64_to_eui64(0x0200000000000001ULL);
    context.source_short = short_addr;
    context.subnet_id = subnet;
    context.asn = asn;
    return context;
}

void expect_blocked(const std::string& attack, const Result<OpenWireResult>& result,
                    ErrorCode expected) {
    if (!result.ok() && result.status().code == expected) {
        std::cout << "  [BLOCKED] " << attack << " -> " << error_code_name(expected) << '\n';
    } else {
        ++g_failures;
        std::cout << "  [FAILURE] " << attack << " expected " << error_code_name(expected)
                  << ", got " << (result.ok() ? "SUCCESS" : error_code_name(result.status().code))
                  << '\n';
    }
}

// Attacker-side frame builder using a stolen low-privilege key, bypassing the
// engine's seal-time role policy.
Bytes forge_with_key(const std::array<Byte, kAes128KeyBytes>& key, std::uint8_t key_index,
                     SecurityLevel level, const NonceContext& context, const Bytes& payload) {
    AuxSecurityHeader ash;
    ash.level = level;
    ash.key_mode = KeyIdMode::KeyIndex;
    ash.key_index = key_index;
    ash.control_raw = make_security_control(ash.level, ash.key_mode);
    Bytes ash_bytes = ash.encode();

    Bytes header = wire::build_core_header(context, FrameClass::ControlCommand);
    header.insert(header.end(), ash_bytes.begin(), ash_bytes.end());
    const std::size_t mic_len = security_level_info(level).mic_bytes;
    put_be16(header.data(), static_cast<std::uint16_t>(header.size() + payload.size() + mic_len));

    const CcmStarParams params{key, build_nonce(context), ByteSpan(header), mic_len,
                               security_level_info(level).encrypts_payload};
    Result<Bytes> protected_with_mic = ccm_star_seal(params, ByteSpan(payload));
    if (!protected_with_mic.ok()) return {};

    Bytes frame = std::move(header);
    frame.insert(frame.end(), protected_with_mic.value().begin(),
                 protected_with_mic.value().end());
    return frame;
}

} // namespace

int main() {
    std::cout << "ISA100.11a (IEC 62734) C++17 security frame engine — gateway demo\n";
    std::cout << "====================================================================\n";

    FrameEngine engine;
    engine.key_store().add(KeyCredential::join_key(
        1, hex_key("101112131415161718191a1b1c1d1e1f"), "provisioned-join-key"));
    engine.key_store().add(KeyCredential::master_key(
        2, hex_key("202122232425262728292a2b2c2d2e2f"), "security-manager-master"));
    KeyCredential session = KeyCredential::session_key(
        3, hex_key("303132333435363738393a3b3c3d3e3f"), "peer-session-key");
    engine.key_store().add(session);

    PeerContract peer(0x0200000000000001ULL, 0x1234, 0x000A, /*window=*/64, /*nonces=*/512);
    peer.bound_key_index = 3;
    peer.min_mic_bits = 32;
    engine.peer_registry().upsert(std::move(peer));

    const Bytes valve_command = text_bytes("VALVE_ID=7;POSITION=75;CMD=OPEN");
    const NonceContext command_context = peer_context(/*asn=*/123456);

    SealWireRequest request;
    request.frame_class = FrameClass::ControlCommand;
    request.identity = command_context;
    request.level = SecurityLevel::EncMic128;
    request.key = session;
    request.payload = ByteSpan(valve_command);

    Result<SealWireResult> sealed = engine.seal_wire(request);
    if (!sealed.ok()) {
        std::cout << "Sealing failed: " << sealed.status().message << '\n';
        return 1;
    }
    std::cout << "[OK] Sealed valve control frame (" << sealed.value().frame.size()
              << " octets), Nonce=" << hex_string(sealed.value().nonce) << '\n';

    Result<OpenWireResult> opened = engine.open_wire(ByteSpan(sealed.value().frame));
    if (!opened.ok()) {
        std::cout << "Legitimate frame rejected: " << error_code_name(opened.status().code)
                  << " " << opened.status().message << '\n';
        return 1;
    }
    std::cout << "[OK] Device authenticated and recovered payload: "
              << std::string(opened.value().payload.begin(), opened.value().payload.end()) << '\n';

    std::cout << "\nAttack scenarios:\n";

    expect_blocked("replay of the exact valve frame",
                   engine.open_wire(ByteSpan(sealed.value().frame)), ErrorCode::NonceReuse);

    const Bytes old_payload = text_bytes("OLD_VALVE_COMMAND");
    SealWireRequest ancient_request;
    ancient_request.frame_class = FrameClass::ControlCommand;
    ancient_request.identity = peer_context(1000);
    ancient_request.level = SecurityLevel::EncMic128;
    ancient_request.key = session;
    ancient_request.payload = ByteSpan(old_payload);
    Result<SealWireResult> ancient = engine.seal_wire(ancient_request);
    if (ancient.ok()) {
        expect_blocked("captured frame with ASN outside the sliding window",
                       engine.open_wire(ByteSpan(ancient.value().frame)), ErrorCode::ReplayDetected);
    }

    const Bytes join_forgery = forge_with_key(
        engine.key_store().find(KeyRole::Join, 1, ByteSpan{})->key, 1,
        SecurityLevel::EncMic128, peer_context(200000), valve_command);
    expect_blocked("Join Key forged valve command (role escalation)",
                   engine.open_wire(ByteSpan(join_forgery)), ErrorCode::KeyRoleViolation);

    Bytes downgraded = sealed.value().frame;
    downgraded[wire::kCoreHeaderBytes] =
        make_security_control(SecurityLevel::Mic32, KeyIdMode::KeyIndex);
    expect_blocked("MIC-128 -> MIC-32 Security Control downgrade",
                    engine.open_wire(ByteSpan(downgraded)), ErrorCode::MicLengthDowngrade);

    SealWireRequest cross_request;
    cross_request.frame_class = FrameClass::ControlCommand;
    cross_request.identity = peer_context(300000, /*subnet=*/0x000B);
    cross_request.level = SecurityLevel::EncMic128;
    cross_request.key = session;
    cross_request.payload = ByteSpan(valve_command);
    Result<SealWireResult> cross_subnet = engine.seal_wire(cross_request);
    if (cross_subnet.ok()) {
        expect_blocked("cross-subnet injection (subnet 0x000B vs contract 0x000A)",
                        engine.open_wire(ByteSpan(cross_subnet.value().frame)),
                        ErrorCode::CrossSubnetInjection);
    }

    Bytes smuggled = sealed.value().frame;
    smuggled.insert(smuggled.end(), {0x41, 0x42, 0x43, 0x44});
    expect_blocked("trailing plaintext appended after frame boundary",
                   engine.open_wire(ByteSpan(smuggled)), ErrorCode::TrailingPlaintext);

    Bytes tampered_mic = sealed.value().frame;
    tampered_mic.back() = static_cast<Byte>(tampered_mic.back() ^ 0xFF);
    expect_blocked("tampered MIC byte",
                   engine.open_wire(ByteSpan(tampered_mic)), ErrorCode::MicInvalid);

    std::cout << "\nDemo result: " << (g_failures == 0 ? "ALL ATTACKS BLOCKED" : "FAILURES PRESENT")
              << '\n';
    return g_failures == 0 ? 0 : 1;
}
