#include "someipsec/security_gateway.hpp"
#include "test_builders.hpp"
#include "test_framework.hpp"

using namespace someipsec;
using namespace someipsec_test;

namespace {

constexpr std::uint32_t kClient = 0x00000042U;
constexpr std::uint16_t kService = 0x4711U;
constexpr std::uint16_t kInstance = 0x0001U;

HmacKey key(const std::string& secret) {
    return HmacKey(secret.begin(), secret.end());
}

std::vector<Byte> offerEntries() {
    return makeSdEntry(kSdEntryOfferService, kService, kInstance, 10U, 2U,
                       1U);
}

SecurityGateway makeGateway() {
    GatewayConfig config;
    config.tpLimits.maxReassembledBytes = 4096U;
    config.tpLimits.maxFragments = 16U;
    SecurityGateway gateway(config);
    gateway.registerSource(kClient, key("vehicle-psk-001"));
    gateway.authorizeOffer(kClient, kService, kInstance);
    return gateway;
}

}  // namespace

TEST_CASE(gateway_accepts_authenticated_offer) {
    SecurityGateway gateway = makeGateway();
    const auto datagram = buildSdDatagram(
        key("vehicle-psk-001"), kClient, 1U, true, 1U, offerEntries());

    auto result = gateway.processDatagram(datagram.data(), datagram.size());
    REQUIRE(result.ok());
    REQUIRE(result.value().isServiceDiscovery);
    REQUIRE(result.value().sd.entries.size() == 1U);
    REQUIRE(result.value().sd.entries[0].isOffer());
}

TEST_CASE(gateway_rejects_forged_tag) {
    SecurityGateway gateway = makeGateway();
    auto datagram = buildSdDatagram(
        key("vehicle-psk-001"), kClient, 1U, true, 1U, offerEntries());
    datagram[datagram.size() - 1U] =
        static_cast<Byte>(datagram.back() ^ 0x80U);

    REQUIRE_ERROR(gateway.processDatagram(datagram.data(), datagram.size()),
                  SecError::BadMac);
}

TEST_CASE(gateway_rejects_wrong_key) {
    SecurityGateway gateway = makeGateway();
    const auto datagram = buildSdDatagram(
        key("attacker-secret"), kClient, 1U, true, 1U, offerEntries());
    REQUIRE_ERROR(gateway.processDatagram(datagram.data(), datagram.size()),
                  SecError::BadMac);
}

TEST_CASE(gateway_rejects_unknown_source) {
    SecurityGateway gateway = makeGateway();
    const auto datagram = buildSdDatagram(
        key("vehicle-psk-001"), 0x9999U, 1U, true, 1U, offerEntries());
    REQUIRE_ERROR(gateway.processDatagram(datagram.data(), datagram.size()),
                  SecError::UnknownSource);
}

TEST_CASE(gateway_rejects_unauthorized_offer) {
    SecurityGateway gateway = makeGateway();
    const auto rogue =
        makeSdEntry(kSdEntryOfferService, 0x6666U, kInstance, 10U, 1U, 1U);
    const auto datagram = buildSdDatagram(
        key("vehicle-psk-001"), kClient, 1U, true, 1U, rogue);
    REQUIRE_ERROR(gateway.processDatagram(datagram.data(), datagram.size()),
                  SecError::UnauthorizedOffer);
}

TEST_CASE(gateway_allows_stop_offer_without_new_authorization) {
    SecurityGateway gateway = makeGateway();
    const auto offer = buildSdDatagram(
        key("vehicle-psk-001"), kClient, 1U, true, 1U, offerEntries());
    REQUIRE(gateway.processDatagram(offer.data(), offer.size()).ok());

    const auto stop = makeSdEntry(
        kSdEntryStopOfferService, kService, kInstance, 0U, 2U, 1U);
    const auto stopDatagram = buildSdDatagram(
        key("vehicle-psk-001"), kClient, 2U, false, 2U, stop);
    auto result =
        gateway.processDatagram(stopDatagram.data(), stopDatagram.size());
    REQUIRE(result.ok());
    REQUIRE(result.value().sd.entries[0].isStopOffer());
}

TEST_CASE(gateway_blocks_replayed_sd_after_reboot) {
    SecurityGateway gateway = makeGateway();

    auto first = buildSdDatagram(
        key("vehicle-psk-001"), kClient, 1U, true, 100U, offerEntries());
    REQUIRE(gateway.processDatagram(first.data(), first.size()).ok());

    auto steady = buildSdDatagram(
        key("vehicle-psk-001"), kClient, 2U, false, 101U, offerEntries());
    REQUIRE(gateway.processDatagram(steady.data(), steady.size()).ok());

    // Attacker replays the pre-reboot message verbatim.
    REQUIRE_ERROR(gateway.processDatagram(first.data(), first.size()),
                  SecError::Replay);

    // ECU reboots. The reboot edge itself must advance the freshness counter.
    auto rebooted = buildSdDatagram(
        key("vehicle-psk-001"), kClient, 3U, true, 200U, offerEntries());
    REQUIRE(gateway.processDatagram(rebooted.data(), rebooted.size()).ok());

    // Old freshness counters remain invalid after reboot.
    auto oldCounter = buildSdDatagram(
        key("vehicle-psk-001"), kClient, 4U, false, 101U, offerEntries());
    REQUIRE_ERROR(
        gateway.processDatagram(oldCounter.data(), oldCounter.size()),
        SecError::Replay);

    auto resumed = buildSdDatagram(
        key("vehicle-psk-001"), kClient, 5U, false, 201U, offerEntries());
    REQUIRE(gateway.processDatagram(resumed.data(), resumed.size()).ok());
}

TEST_CASE(gateway_tampered_entry_invalidates_tag) {
    SecurityGateway gateway = makeGateway();
    auto datagram = buildSdDatagram(
        key("vehicle-psk-001"), kClient, 1U, true, 1U, offerEntries());

    // Flip the advertised Service ID without recomputing the tag.
    const std::size_t entryServiceIdOffset =
        16U + 12U + 5U;  // SOME/IP + SD headers + entry offset.
    datagram[entryServiceIdOffset] = 0x66U;
    REQUIRE_ERROR(gateway.processDatagram(datagram.data(), datagram.size()),
                  SecError::BadMac);
}

TEST_CASE(gateway_rpc_session_tracking) {
    SecurityGateway gateway = makeGateway();
    auto rpc = [](std::uint16_t sessionId) {
        SomeIpHeader header = makeHeader(
            0x3000U, 0x0001U, 0x0007U, sessionId,
            SomeIpMessageType::Request);
        return buildSomeIp(header, {0x01U});
    };

    const auto first = rpc(1U);
    REQUIRE(gateway.processDatagram(first.data(), first.size()).ok());
    const auto duplicate = rpc(1U);
    REQUIRE_ERROR(
        gateway.processDatagram(duplicate.data(), duplicate.size()),
        SecError::Replay);
    const auto skipped = rpc(3U);
    REQUIRE_ERROR(
        gateway.processDatagram(skipped.data(), skipped.size()),
        SecError::BadSession);
    const auto next = rpc(2U);
    REQUIRE(gateway.processDatagram(next.data(), next.size()).ok());
}

TEST_CASE(gateway_reassembles_tp_sd_then_authenticates) {
    SecurityGateway gateway = makeGateway();
    const auto complete = buildSdDatagram(
        key("vehicle-psk-001"), kClient, 1U, true, 1U, offerEntries());

    // Pad entries so the payload exceeds one 16-byte TP segment.
    std::vector<Byte> largeEntries = offerEntries();
    while (largeEntries.size() < 64U) {
        const auto extra = makeSdEntry(
            kSdEntryFindService, 0x5500U +
                static_cast<std::uint16_t>(largeEntries.size()),
            0xFFFFU, 0U);
        largeEntries.insert(largeEntries.end(), extra.begin(), extra.end());
    }
    const auto largeComplete = buildSdDatagram(
        key("vehicle-psk-001"), kClient, 1U, true, 1U, largeEntries);
    const auto fragments = splitIntoTp(largeComplete, 16U);
    REQUIRE(fragments.size() >= 3U);

    for (std::size_t i = 0; i + 1U < fragments.size(); ++i) {
        auto pending = gateway.processDatagram(fragments[i].data(),
                                               fragments[i].size());
        REQUIRE(pending.ok());
        REQUIRE(pending.value().datagram.empty());
    }
    auto done = gateway.processDatagram(fragments.back().data(),
                                        fragments.back().size());
    REQUIRE(done.ok());
    REQUIRE(done.value().isServiceDiscovery);
    SomeIpHeader expectedSdHeader = makeHeader(
        kSdServiceId, kSdMethodId, kClient, 1U,
        SomeIpMessageType::Notification);
    const std::vector<Byte> expectedSd =
        buildSomeIp(expectedSdHeader,
                    std::vector<Byte>(largeComplete.begin() + 16U,
                                      largeComplete.end()));
    REQUIRE(done.value().datagram == expectedSd);
    REQUIRE(gateway.openTpStreamCount() == 0U);

    // Corrupting one fragment must invalidate the final MAC.
    auto corrupted = fragments;
    corrupted[0][20] = static_cast<Byte>(corrupted[0][20] ^ 0x01U);
    bool sawFailure = false;
    for (const auto& fragment : corrupted) {
        auto result = gateway.processDatagram(fragment.data(), fragment.size());
        if (!result.ok()) {
            sawFailure = true;
            break;
        }
    }
    REQUIRE(sawFailure);
}

TEST_CASE(gateway_rejects_tp_overlap_smuggling) {
    SecurityGateway gateway = makeGateway();
    const auto complete = buildSdDatagram(
        key("vehicle-psk-001"), kClient, 1U, true, 1U, offerEntries());
    auto fragments = splitIntoTp(complete, 16U);
    REQUIRE(fragments.size() >= 2U);

    auto first = gateway.processDatagram(fragments[0].data(),
                                         fragments[0].size());
    REQUIRE(first.ok());

    // Replay the same first segment with its original offset.
    REQUIRE_ERROR(gateway.processDatagram(fragments[0].data(),
                                          fragments[0].size()),
                  SecError::TpOverlap);
}

int main() {
    return runAll("gateway");
}
