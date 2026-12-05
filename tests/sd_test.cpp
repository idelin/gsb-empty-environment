#include "someipsec/sd_message.hpp"
#include "someipsec/session_tracker.hpp"
#include "test_builders.hpp"
#include "test_framework.hpp"

using namespace someipsec;
using namespace someipsec_test;

namespace {

std::vector<Byte> minimalEntries() {
    return makeSdEntry(kSdEntryFindService, 0x1234U, 0xFFFFU, 0U);
}

}  // namespace

TEST_CASE(sd_parses_header_entries_options_and_trailer) {
    std::vector<Byte> entries = makeSdEntry(
        kSdEntryOfferService, 0x1000U, 0x0001U, 10U, 0x00000002U, 1U);
    std::vector<Byte> optionPayload = {192U, 168U, 1U, 10U, 0U,
                                       17U, 0U, 80U};
    std::vector<Byte> options = makeOption(0x04U, optionPayload);
    std::vector<Byte> payload =
        buildSdPayload(true, true, entries, options, 42U);

    Result<SdMessage> parsed = parseSdPayload(payload.data(), payload.size());
    REQUIRE(parsed.ok());
    REQUIRE(parsed.value().reboot);
    REQUIRE(parsed.value().unicast);
    REQUIRE(parsed.value().freshnessCounter == 42U);
    REQUIRE(parsed.value().entries.size() == 1U);
    REQUIRE(parsed.value().entries[0].serviceId == 0x1000U);
    REQUIRE(parsed.value().entries[0].instanceId == 0x0001U);
    REQUIRE(parsed.value().entries[0].ttl == 10U);
    REQUIRE(parsed.value().entries[0].minorVersion == 2U);
    REQUIRE(parsed.value().entries[0].isOffer());
    REQUIRE(parsed.value().options.size() == 1U);
    REQUIRE(parsed.value().options[0].type == 0x04U);
    REQUIRE(parsed.value().options[0].payload.size() ==
            optionPayload.size());
}

TEST_CASE(sd_rejects_nonzero_reserved_bytes) {
    std::vector<Byte> payload =
        buildSdPayload(true, false, minimalEntries(), {}, 1U);
    payload[2] = 0x7FU;
    REQUIRE_ERROR(parseSdPayload(payload.data(), payload.size()),
                  SecError::SdBadReserved);
}

TEST_CASE(sd_rejects_entries_length_not_multiple_of_16) {
    std::vector<Byte> payload =
        buildSdPayload(true, false, minimalEntries(), {}, 1U);
    writeU32(payload.data() + 4U, 15U);  // Corrupt Entries Length.
    REQUIRE_ERROR(parseSdPayload(payload.data(), payload.size()),
                  SecError::SdBadLength);
}

TEST_CASE(sd_rejects_unknown_entry_type) {
    std::vector<Byte> entries = minimalEntries();
    entries[0] = 0x55U;
    std::vector<Byte> payload =
        buildSdPayload(true, false, entries, {}, 1U);
    REQUIRE_ERROR(parseSdPayload(payload.data(), payload.size()),
                  SecError::SdBadEntry);
}

TEST_CASE(sd_rejects_option_running_past_array) {
    std::vector<Byte> entries = minimalEntries();
    std::vector<Byte> options = makeOption(0x01U, {1U, 2U, 3U});
    std::vector<Byte> payload =
        buildSdPayload(true, false, entries, options, 1U);
    // Claim more option bytes than actually exist.
    writeU32(payload.data() + 8U,
             static_cast<std::uint32_t>(options.size()) + 4U);
    REQUIRE_ERROR(parseSdPayload(payload.data(), payload.size()),
                  SecError::SdBadLength);
}

TEST_CASE(sd_rejects_inconsistent_internal_option_length) {
    std::vector<Byte> entries = minimalEntries();
    std::vector<Byte> options = makeOption(0x01U, {1U, 2U, 3U});
    std::vector<Byte> payload =
        buildSdPayload(true, false, entries, options, 1U);
    writeU16(payload.data() + 12U + entries.size(), 0xFFFFU);
    REQUIRE_ERROR(parseSdPayload(payload.data(), payload.size()),
                  SecError::SdBadOption);
}

TEST_CASE(sd_rejects_entry_option_index_outside_array) {
    // Entry references two options while the Options array is empty.
    std::vector<Byte> entries = makeSdEntry(
        kSdEntryOfferService, 1U, 1U, 5U, 1U, 1U, 0U, 2U);
    std::vector<Byte> payload =
        buildSdPayload(true, false, entries, {}, 1U);
    REQUIRE_ERROR(parseSdPayload(payload.data(), payload.size()),
                  SecError::SdBadOptionIndex);
}

TEST_CASE(sd_rejects_smuggled_trailing_bytes) {
    std::vector<Byte> payload =
        buildSdPayload(true, false, minimalEntries(), {}, 1U);
    payload.push_back(0x41U);
    REQUIRE_ERROR(parseSdPayload(payload.data(), payload.size()),
                  SecError::SdBadLength);
}

TEST_CASE(sd_rejects_missing_authentication_trailer) {
    std::vector<Byte> payload =
        buildSdPayload(true, false, minimalEntries(), {}, 1U);
    payload.resize(payload.size() - 1U);
    REQUIRE_ERROR(parseSdPayload(payload.data(), payload.size()),
                  SecError::SdBadLength);
}

TEST_CASE(rpc_session_enforces_monotonic_wrapping_sequence) {
    SessionTracker tracker;
    REQUIRE(tracker.checkRpcSession(7U, 9U, 1U).ok());
    REQUIRE(tracker.checkRpcSession(7U, 9U, 2U).ok());
    REQUIRE_ERROR(tracker.checkRpcSession(7U, 9U, 2U), SecError::Replay);
    REQUIRE_ERROR(tracker.checkRpcSession(7U, 9U, 4U), SecError::BadSession);
    REQUIRE(tracker.checkRpcSession(7U, 9U, 3U).ok());

    SessionTracker wrapping;
    REQUIRE(wrapping.checkRpcSession(7U, 9U, 0xFFFFU).ok());
    REQUIRE(wrapping.checkRpcSession(7U, 9U, 1U).ok());
    REQUIRE_ERROR(wrapping.checkRpcSession(7U, 9U, 0U),
                  SecError::BadSession);
}

TEST_CASE(sd_session_reboot_and_freshness_state_machine) {
    SessionTracker tracker;

    // First message must carry Reboot=1.
    REQUIRE_ERROR(tracker.checkSdSession(9U, false, 1U),
                  SecError::RebootSequence);
    REQUIRE(tracker.checkSdSession(9U, true, 100U).ok());

    // Reboot flag must clear on the next message.
    REQUIRE_ERROR(tracker.checkSdSession(9U, true, 101U),
                  SecError::RebootSequence);
    REQUIRE(tracker.checkSdSession(9U, false, 101U).ok());

    // Replayed and backwards counters are rejected.
    REQUIRE_ERROR(tracker.checkSdSession(9U, false, 101U),
                  SecError::Replay);
    REQUIRE_ERROR(tracker.checkSdSession(9U, false, 50U),
                  SecError::Replay);

    // A legitimate reboot edge is accepted, but an old counter still fails.
    REQUIRE(tracker.checkSdSession(9U, true, 200U).ok());
    REQUIRE_ERROR(tracker.checkSdSession(9U, true, 150U),
                  SecError::RebootSequence);
    REQUIRE_ERROR(tracker.checkSdSession(9U, false, 150U),
                  SecError::Replay);
    REQUIRE(tracker.checkSdSession(9U, false, 201U).ok());
}

int main() {
    return runAll("sd");
}
