#include "test_support.hpp"

#include "quic_gateway/anti_amplification.hpp"
#include "quic_gateway/retry_token.hpp"
#include "quic_gateway/version_negotiation.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace {

using quic_gateway::ConnectionId;
using quic_gateway::Endpoint;
using quic_gateway::RetryReplayCache;
using quic_gateway::RetryTokenCodec;
using quic_gateway::RetryTokenStatus;
using quic_gateway::RetryTokenVerification;
using quic_gateway::VersionNegotiationStatus;
using quic_gateway::ByteView;

Endpoint source_endpoint() {
    return Endpoint::ipv4(192U, 0U, 2U, 1U, 4433U);
}

std::array<quic_gateway::Byte, RetryTokenCodec::kNonceSize> nonce_filled(
    quic_gateway::Byte value) {
    std::array<quic_gateway::Byte, RetryTokenCodec::kNonceSize> nonce{};
    nonce.fill(value);
    return nonce;
}

void test_anti_amplification_exact_three_times_budget() {
    quic_gateway::AntiAmplification budget;
    const Endpoint source = source_endpoint();
    const ConnectionId dcid = test_support::make_cid({0x01U, 0x02U});

    CHECK(budget.record_received(source, dcid, 1000U));
    const auto snapshot = budget.snapshot(source, dcid);
    CHECK(snapshot.has_value());
    if (snapshot.has_value()) {
        CHECK(snapshot->received_bytes == 1000U);
        CHECK(snapshot->budget_bytes == 3000U);
        CHECK(snapshot->remaining_bytes == 3000U);
        CHECK(!snapshot->source_verified);
    }

    const auto over_budget = budget.request_send(source, dcid, 3001U);
    CHECK(!over_budget.allowed);
    CHECK(over_budget.remaining_bytes == 3000U);
    CHECK(over_budget.sent_bytes == 0U);

    const auto exact_budget = budget.request_send(source, dcid, 3000U);
    CHECK(exact_budget.allowed);
    CHECK(exact_budget.remaining_bytes == 0U);
    CHECK(exact_budget.sent_bytes == 3000U);

    const auto after_exhausted = budget.request_send(source, dcid, 1U);
    CHECK(!after_exhausted.allowed);
    CHECK(after_exhausted.remaining_bytes == 0U);
    CHECK(after_exhausted.sent_bytes == 3000U);
}

void test_anti_amplification_is_keyed_by_ip_port_and_dcid() {
    quic_gateway::AntiAmplification budget;
    const Endpoint source = source_endpoint();
    const Endpoint other_port = Endpoint::ipv4(192U, 0U, 2U, 1U, 4434U);
    const Endpoint other_ip = Endpoint::ipv4(192U, 0U, 2U, 2U, 4433U);
    const ConnectionId cid_a = test_support::make_cid({0x01U});
    const ConnectionId cid_b = test_support::make_cid({0x02U});

    CHECK(budget.record_received(source, cid_a, 10U));
    CHECK(budget.record_received(source, cid_b, 100U));
    CHECK(budget.record_received(other_port, cid_a, 20U));
    CHECK(budget.record_received(other_ip, cid_a, 30U));

    CHECK(budget.request_send(source, cid_a, 30U).allowed);
    CHECK(budget.request_send(source, cid_b, 300U).allowed);
    CHECK(budget.request_send(other_port, cid_a, 60U).allowed);
    CHECK(budget.request_send(other_ip, cid_a, 90U).allowed);
    CHECK(!budget.request_send(source, cid_a, 1U).allowed);
    CHECK(!budget.request_send(source,
                               test_support::make_cid({0x03U, 1U}), 1U)
               .allowed);
}

void test_anti_amplification_verification_and_overflow() {
    quic_gateway::AntiAmplification budget;
    const Endpoint source = source_endpoint();
    const ConnectionId dcid = test_support::make_cid({0x01U});

    CHECK(!budget.mark_source_verified(source, dcid));
    CHECK(!budget.request_send(source, dcid, 1U).allowed);

    CHECK(budget.record_received(source, dcid, 100U));
    const auto before_verification = budget.request_send(source, dcid, 301U);
    CHECK(!before_verification.allowed);
    CHECK(before_verification.remaining_bytes == 300U);
    CHECK(budget.mark_source_verified(source, dcid));
    CHECK(budget.request_send(source, dcid, 1000U).allowed);
    const auto verified_snapshot = budget.snapshot(source, dcid);
    CHECK(verified_snapshot.has_value());
    if (verified_snapshot.has_value()) {
        CHECK(verified_snapshot->source_verified);
        CHECK(verified_snapshot->remaining_bytes ==
              std::numeric_limits<std::uint64_t>::max());
    }

    quic_gateway::AntiAmplification overflow_budget;
    const ConnectionId overflow_dcid = test_support::make_cid({0x02U});
    CHECK(overflow_budget.record_received(
        source, overflow_dcid,
        std::numeric_limits<std::size_t>::max()));
    const auto saturated = overflow_budget.snapshot(source, overflow_dcid);
    CHECK(saturated.has_value());
    if (saturated.has_value()) {
        CHECK(saturated->received_bytes ==
              std::numeric_limits<std::uint64_t>::max());
        CHECK(saturated->budget_bytes ==
              std::numeric_limits<std::uint64_t>::max());
    }
    CHECK(overflow_budget
              .request_send(source, overflow_dcid,
                            std::numeric_limits<std::size_t>::max())
              .allowed);
    CHECK(!overflow_budget.request_send(source, overflow_dcid, 1U).allowed);
    CHECK(overflow_budget.record_received(source, overflow_dcid, 1U));
    CHECK(!overflow_budget.request_send(source, overflow_dcid, 1U).allowed);
}

void test_retry_token_round_trip_and_bindings() {
    const Endpoint source = source_endpoint();
    const Endpoint other_ip = Endpoint::ipv4(192U, 0U, 2U, 9U, 4433U);
    const Endpoint other_port = Endpoint::ipv4(192U, 0U, 2U, 1U, 4434U);
    const ConnectionId odcid =
        test_support::make_cid({0x10U, 0x20U, 0x30U, 0x40U});
    const auto nonce = nonce_filled(0x5aU);
    RetryTokenCodec codec(test_support::string_view_bytes("server-secret"));

    const std::vector<quic_gateway::Byte> token = codec.issue(
        source, odcid, 1U, 1000U,
        ByteView(nonce.data(), nonce.size()));
    CHECK(!token.empty());
    CHECK(token.size() <= 105U);

    const RetryTokenVerification valid = codec.inspect(
        ByteView(token.data(), token.size()), source, 1U, 1001U);
    CHECK(valid.ok());
    CHECK(valid.metadata.source == source);
    CHECK(valid.metadata.original_dcid == odcid);
    CHECK(valid.metadata.issued_at == 1000U);
    CHECK(valid.metadata.quic_version == 1U);

    const auto wrong_ip = codec.inspect(
        ByteView(token.data(), token.size()), other_ip, 1U, 1001U);
    CHECK(wrong_ip.status == RetryTokenStatus::WrongSource);
    const auto wrong_port = codec.inspect(
        ByteView(token.data(), token.size()), other_port, 1U, 1001U);
    CHECK(wrong_port.status == RetryTokenStatus::WrongSource);
    const auto wrong_version = codec.inspect(
        ByteView(token.data(), token.size()), source, 2U, 1001U);
    CHECK(wrong_version.status == RetryTokenStatus::VersionMismatch);
}

void test_retry_token_expiry_and_future_window() {
    const Endpoint source = source_endpoint();
    const ConnectionId odcid = test_support::make_cid({0x01U});
    quic_gateway::RetryTokenPolicy policy;
    policy.ttl_seconds = 30U;
    policy.max_future_skew_seconds = 5U;
    RetryTokenCodec codec(test_support::string_view_bytes("ttl-secret"),
                          policy);
    const auto nonce = nonce_filled(0x11U);
    const std::vector<quic_gateway::Byte> token = codec.issue(
        source, odcid, 1U, 1000U,
        ByteView(nonce.data(), nonce.size()));

    CHECK(codec.inspect(ByteView(token.data(), token.size()), source, 1U,
                        1030U)
              .ok());
    CHECK(codec.inspect(ByteView(token.data(), token.size()), source, 1U,
                        1031U)
              .status == RetryTokenStatus::Expired);

    const auto future_nonce = nonce_filled(0x22U);
    const std::vector<quic_gateway::Byte> future_token = codec.issue(
        source, odcid, 1U, 1010U,
        ByteView(future_nonce.data(), future_nonce.size()));
    CHECK(codec.inspect(ByteView(future_token.data(), future_token.size()),
                        source, 1U, 1004U)
              .status == RetryTokenStatus::NotYetValid);
    CHECK(codec.inspect(ByteView(future_token.data(), future_token.size()),
                        source, 1U, 1005U)
              .ok());
}

void test_retry_token_tamper_and_wrong_key() {
    const Endpoint source = source_endpoint();
    const ConnectionId odcid = test_support::make_cid({0x01U});
    const auto nonce = nonce_filled(0x33U);
    RetryTokenCodec codec(test_support::string_view_bytes("good-secret"));
    RetryTokenCodec other(test_support::string_view_bytes("other-secret"));

    const std::vector<quic_gateway::Byte> token = codec.issue(
        source, odcid, 1U, 1000U,
        ByteView(nonce.data(), nonce.size()));
    CHECK(!token.empty());

    std::vector<quic_gateway::Byte> tampered = token;
    tampered[tampered.size() - 1U] = static_cast<quic_gateway::Byte>(
        tampered[tampered.size() - 1U] ^ 0x01U);
    CHECK(codec.inspect(ByteView(tampered.data(), tampered.size()), source,
                        1U, 1001U)
              .status == RetryTokenStatus::BadSignature);
    CHECK(other.inspect(ByteView(token.data(), token.size()), source, 1U,
                        1001U)
              .status == RetryTokenStatus::BadSignature);

    std::vector<quic_gateway::Byte> truncated = token;
    truncated.resize(20U);
    CHECK(codec.inspect(ByteView(truncated.data(), truncated.size()), source,
                        1U, 1001U)
              .status == RetryTokenStatus::Malformed);
}

void test_retry_token_replay_rejection() {
    const Endpoint source = source_endpoint();
    const Endpoint attacker = Endpoint::ipv4(198U, 51U, 100U, 1U, 4433U);
    const ConnectionId odcid = test_support::make_cid({0x01U});
    const auto nonce = nonce_filled(0x44U);
    RetryTokenCodec codec(test_support::string_view_bytes("replay-secret"));
    RetryReplayCache cache;

    const std::vector<quic_gateway::Byte> token = codec.issue(
        source, odcid, 1U, 1000U,
        ByteView(nonce.data(), nonce.size()));
    CHECK(!token.empty());

    CHECK(codec
              .verify(ByteView(token.data(), token.size()), attacker, 1U,
                      1001U, cache)
              .status == RetryTokenStatus::WrongSource);
    CHECK(codec
              .verify(ByteView(token.data(), token.size()), source, 1U,
                      1001U, cache)
              .ok());
    CHECK(codec
              .verify(ByteView(token.data(), token.size()), source, 1U,
                      1001U, cache)
              .status == RetryTokenStatus::Replayed);
    CHECK(cache.size() == 1U);

    RetryReplayCache expiry_boundary_cache;
    CHECK(codec
              .verify(ByteView(token.data(), token.size()), source, 1U,
                      1030U, expiry_boundary_cache)
              .ok());
    CHECK(codec
              .verify(ByteView(token.data(), token.size()), source, 1U,
                      1030U, expiry_boundary_cache)
              .status == RetryTokenStatus::Replayed);
}

void test_retry_replay_cache_capacity() {
    const Endpoint source = source_endpoint();
    const ConnectionId odcid = test_support::make_cid({0x01U});
    RetryTokenCodec codec(test_support::string_view_bytes("cap-secret"));
    RetryReplayCache cache(1U);

    const auto nonce_a = nonce_filled(0x55U);
    const auto nonce_b = nonce_filled(0x66U);
    const std::vector<quic_gateway::Byte> token_a = codec.issue(
        source, odcid, 1U, 1000U,
        ByteView(nonce_a.data(), nonce_a.size()));
    const std::vector<quic_gateway::Byte> token_b = codec.issue(
        source, odcid, 1U, 1000U,
        ByteView(nonce_b.data(), nonce_b.size()));

    CHECK(codec
              .verify(ByteView(token_a.data(), token_a.size()), source, 1U,
                      1001U, cache)
              .ok());
    CHECK(codec
              .verify(ByteView(token_b.data(), token_b.size()), source, 1U,
                      1001U, cache)
              .status == RetryTokenStatus::ReplayCacheFull);
}

void test_retry_token_ipv6_and_max_odcid() {
    std::array<quic_gateway::Byte, 16> ipv6_address{};
    ipv6_address.fill(0x7fU);
    const Endpoint source =
        Endpoint::ipv6(ipv6_address, 8443U);
    std::vector<quic_gateway::Byte> odcid_bytes(20U, 0x99U);
    const ConnectionId odcid = *ConnectionId::from_bytes(
        ByteView(odcid_bytes.data(), odcid_bytes.size()));
    const auto nonce = nonce_filled(0x77U);
    RetryTokenCodec codec(test_support::string_view_bytes("v6-secret"));
    const std::vector<quic_gateway::Byte> token = codec.issue(
        source, odcid, 2U, 1000U,
        ByteView(nonce.data(), nonce.size()));
    const auto verified = codec.inspect(
        ByteView(token.data(), token.size()), source, 2U, 1001U);
    CHECK(verified.ok());
    CHECK(verified.metadata.source == source);
    CHECK(verified.metadata.original_dcid == odcid);
}

void test_version_negotiation_generation_uses_random_unused_bits() {
    const ConnectionId dcid = test_support::make_cid({0x01U, 0x02U});
    const ConnectionId scid = test_support::make_cid({0x03U});
    const std::vector<std::uint32_t> versions{
        static_cast<std::uint32_t>(quic_gateway::QuicVersion::Version1)};
    int random_calls = 0;
    const std::vector<quic_gateway::Byte> packet =
        quic_gateway::make_version_negotiation(
            dcid, scid, versions, [&random_calls]() {
                ++random_calls;
                return static_cast<quic_gateway::Byte>(0xa5U);
            });
    CHECK(random_calls == 1);
    CHECK(!packet.empty());
    CHECK((packet[0] & 0x40U) == 0U);
    CHECK((packet[0] & 0x80U) != 0U);
    CHECK((packet[0] & 0x3fU) == 0x25U);

    const auto parsed = quic_gateway::parse_version_negotiation(
        ByteView(packet.data(), packet.size()));
    CHECK(parsed.ok());
    CHECK(parsed.info.unused_bits == 0x25U);
    CHECK(parsed.info.dcid == dcid);
    CHECK(parsed.info.scid == scid);
    CHECK(parsed.info.offered_versions.size() == 1U);
    CHECK(parsed.info.offered_versions[0] ==
          static_cast<std::uint32_t>(quic_gateway::QuicVersion::Version1));

    CHECK(quic_gateway::make_version_negotiation(dcid, scid, {}) .empty());
    CHECK(quic_gateway::make_version_negotiation(dcid, scid, {0U}).empty());
}

void test_forged_version_negotiation_downgrade_is_rejected() {
    const ConnectionId dcid = test_support::make_cid({0x01U, 0x02U});
    const ConnectionId scid = test_support::make_cid({0x03U});
    const std::uint32_t v1 =
        static_cast<std::uint32_t>(quic_gateway::QuicVersion::Version1);
    const std::uint32_t v2 =
        static_cast<std::uint32_t>(quic_gateway::QuicVersion::Version2);
    const std::vector<std::uint32_t> supported{v1, v2};

    const std::vector<quic_gateway::Byte> forged =
        quic_gateway::make_version_negotiation(
            dcid, scid, {v1},
            []() { return static_cast<quic_gateway::Byte>(0x00U); });
    const auto rejected = quic_gateway::validate_client_version_negotiation(
        ByteView(forged.data(), forged.size()), supported);
    CHECK(rejected.status ==
          VersionNegotiationStatus::ContainsSupportedVersion);

    const std::vector<quic_gateway::Byte> untrusted_new_version =
        quic_gateway::make_version_negotiation(
            dcid, scid, {0x12345678U},
            []() { return static_cast<quic_gateway::Byte>(0x01U); });
    const auto accepted = quic_gateway::validate_client_version_negotiation(
        ByteView(untrusted_new_version.data(), untrusted_new_version.size()),
        supported);
    CHECK(accepted.ok());
}

void test_version_negotiation_rejects_malformed_packets() {
    const ConnectionId dcid = test_support::make_cid({0x01U, 0x02U});
    const ConnectionId scid = test_support::make_cid({0x03U});
    const std::vector<std::uint32_t> versions{
        static_cast<std::uint32_t>(quic_gateway::QuicVersion::Version2)};
    std::vector<quic_gateway::Byte> packet =
        quic_gateway::make_version_negotiation(
            dcid, scid, versions,
            []() { return static_cast<quic_gateway::Byte>(0x00U); });

    std::vector<quic_gateway::Byte> fixed_bit = packet;
    fixed_bit[0] = static_cast<quic_gateway::Byte>(fixed_bit[0] | 0x40U);
    CHECK(quic_gateway::parse_version_negotiation(
              ByteView(fixed_bit.data(), fixed_bit.size()))
              .status == VersionNegotiationStatus::FixedBitSet);

    std::vector<quic_gateway::Byte> nonzero_version = packet;
    nonzero_version[4] = 0x01U;
    CHECK(quic_gateway::parse_version_negotiation(
              ByteView(nonzero_version.data(), nonzero_version.size()))
              .status == VersionNegotiationStatus::NonZeroVersion);

    std::vector<quic_gateway::Byte> no_versions = packet;
    no_versions.resize(no_versions.size() - 4U);
    CHECK(quic_gateway::parse_version_negotiation(
              ByteView(no_versions.data(), no_versions.size()))
              .status == VersionNegotiationStatus::EmptyVersionList);

    std::vector<quic_gateway::Byte> zero_offered = packet;
    zero_offered[zero_offered.size() - 4U] = 0U;
    zero_offered[zero_offered.size() - 3U] = 0U;
    zero_offered[zero_offered.size() - 2U] = 0U;
    zero_offered[zero_offered.size() - 1U] = 0U;
    CHECK(quic_gateway::parse_version_negotiation(
              ByteView(zero_offered.data(), zero_offered.size()))
              .status == VersionNegotiationStatus::VersionZeroOffered);

    std::vector<quic_gateway::Byte> trailing = packet;
    trailing.push_back(0xaaU);
    CHECK(quic_gateway::parse_version_negotiation(
              ByteView(trailing.data(), trailing.size()))
              .status == VersionNegotiationStatus::Malformed);
}

void test_version_negotiation_connection_id_binding() {
    const ConnectionId actual_dcid =
        test_support::make_cid({0x01U, 0x02U});
    const ConnectionId actual_scid = test_support::make_cid({0x03U});
    const ConnectionId wrong_dcid = test_support::make_cid({0x04U});
    const std::vector<std::uint32_t> versions{
        static_cast<std::uint32_t>(quic_gateway::QuicVersion::Version2)};
    const std::vector<quic_gateway::Byte> packet =
        quic_gateway::make_version_negotiation(
            actual_dcid, actual_scid, versions,
            []() { return static_cast<quic_gateway::Byte>(0x00U); });

    const auto wrong_dcid_result =
        quic_gateway::validate_client_version_negotiation(
            ByteView(packet.data(), packet.size()), versions, wrong_dcid,
            actual_scid);
    CHECK(wrong_dcid_result.status ==
          VersionNegotiationStatus::UnexpectedDcid);

    const auto wrong_scid_result =
        quic_gateway::validate_client_version_negotiation(
            ByteView(packet.data(), packet.size()), {0x12345678U},
            actual_dcid, wrong_dcid);
    CHECK(wrong_scid_result.status ==
          VersionNegotiationStatus::UnexpectedScid);
}

}  // namespace

void run_security_tests() {
    test_anti_amplification_exact_three_times_budget();
    test_anti_amplification_is_keyed_by_ip_port_and_dcid();
    test_anti_amplification_verification_and_overflow();
    test_retry_token_round_trip_and_bindings();
    test_retry_token_expiry_and_future_window();
    test_retry_token_tamper_and_wrong_key();
    test_retry_token_replay_rejection();
    test_retry_replay_cache_capacity();
    test_retry_token_ipv6_and_max_odcid();
    test_version_negotiation_generation_uses_random_unused_bits();
    test_forged_version_negotiation_downgrade_is_rejected();
    test_version_negotiation_rejects_malformed_packets();
    test_version_negotiation_connection_id_binding();
}
