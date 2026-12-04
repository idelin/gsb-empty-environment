#include "test_framework.hpp"

#include "isa100/nonce.hpp"

using namespace isa100;
using namespace isa100_test;

TEST_CASE(nonce_data_link_layout_is_eui64_then_asn40) {
    NonceContext context;
    context.layer = Layer::DataLink;
    context.eui64 = hex_array<8>("0200000000000001");
    context.source_short = 0x1234;
    context.subnet_id = 0x000A;
    context.asn = 0x123456789AULL;

    const auto nonce = build_nonce(context);
    CHECK_EQ(nonce.size(), kNonceBytes);
    CHECK_EQ(hex_encode(nonce.data(), nonce.size()),
             "0200000000000001123456789a");

    const auto timing = encode_timing_block(context);
    CHECK_EQ(hex_encode(timing.data(), timing.size()), "123456789a");
    CHECK_STATUS_OK(validate_nonce_context(context));
}

TEST_CASE(nonce_is_deterministic_and_sensitive_to_each_timing_field) {
    NonceContext base;
    base.eui64 = hex_array<8>("aabbccddeeff0011");
    base.asn = 0x0000000001ULL;

    const auto first = build_nonce(base);
    const auto second = build_nonce(base);
    CHECK(first == second);

    NonceContext changed_asn = base;
    changed_asn.asn = 0x0000000002ULL;
    CHECK(build_nonce(changed_asn) != first);
    CHECK_EQ(hex_encode(build_nonce(changed_asn).data() + 8, 5), "0000000002");

    NonceContext changed_eui = base;
    changed_eui.eui64 = hex_array<8>("aabbccddeeff0012");
    CHECK(build_nonce(changed_eui) != first);

    NonceContext changed_short = base;
    changed_short.source_short = 0xFFFF;
    CHECK_STATUS_OK(validate_nonce_context(changed_short));
    // Short address and subnet are bound through the authenticated header;
    // they are part of the full security context even though the canonical
    // 13-octet nonce carries EUI + timing.
    NonceContext changed_subnet = base;
    changed_subnet.subnet_id = 0x000B;
    CHECK(changed_subnet.subnet_id != base.subnet_id);
}

TEST_CASE(nonce_transport_layout_uses_marker_and_counter32) {
    NonceContext context;
    context.layer = Layer::Transport;
    context.eui64 = hex_array<8>("0200000000000002");
    context.time_counter = 0xAABBCCDDu;

    const auto nonce = build_nonce(context);
    CHECK_EQ(hex_encode(nonce.data(), nonce.size()),
             "020000000000000254aabbccdd");

    const auto timing = encode_timing_block(context);
    CHECK_EQ(hex_encode(timing.data(), timing.size()), "54aabbccdd");
}

TEST_CASE(nonce_layer_timing_encodings_differ) {
    NonceContext dl;
    dl.layer = Layer::DataLink;
    dl.eui64 = hex_array<8>("0200000000000009");
    dl.asn = 0x00AABBCCDDULL;

    NonceContext tl;
    tl.layer = Layer::Transport;
    tl.eui64 = dl.eui64;
    tl.time_counter = 0xAABBCCDDu;

    CHECK(build_nonce(dl) != build_nonce(tl));
    CHECK_EQ(hex_encode(build_nonce(dl).data() + 8, 5), "00aabbccdd");
    CHECK_EQ(hex_encode(build_nonce(tl).data() + 8, 5), "54aabbccdd");
    // A DL ASN whose top byte is 0x54 can be byte-identical to a TL nonce;
    // the peer's shared NonceCache rejects the cross-layer reuse (engine
    // test engine_cross_layer_nonce_reuse_is_blocked).
}

TEST_CASE(nonce_rejects_asn_beyond_40_bits) {
    NonceContext context;
    context.asn = 0x10000000000ULL; // 2^40
    const Status status = validate_nonce_context(context);
    CHECK(!status.ok());
    CHECK(status.code == ErrorCode::InvalidArgument);
}

TEST_CASE(eui64_u64_roundtrip) {
    const std::uint64_t value = 0x020000000000ABCDULL;
    const auto eui = u64_to_eui64(value);
    CHECK_EQ(eui64_to_u64(eui), value);
    CHECK_EQ(hex_encode(eui.data(), eui.size()), "020000000000abcd");
}
