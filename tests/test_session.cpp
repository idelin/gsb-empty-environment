#include <memory>

#include "calypso/apdu.hpp"

#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace calypso_test;
using namespace calypso;

TEST(end_to_end_secure_session_commits_all_writes_at_close) {
    auto card = std::make_unique<CalypsoCardEmulator>(createCardConfig());
    ReplayGuard guard;
    SecureSession session(createCredentials(), &guard, constantRng(testSamChallenge()));

    const OpenSessionResult open = session.open(*card, createOpenOptions());
    CHECK_EQ(open.card_challenge, testCardChallenge());
    CHECK_EQ(open.kif, Byte{0x01});
    CHECK_EQ(open.kvc, Byte{0x01});
    CHECK_EQ(session.state(), SessionState::Open);
    CHECK(!session.ratchetChainHex().empty());

    const Bytes original_record = fixedRecord("TICKET-RECORD-0001", 32);
    const Bytes read_before_write = session.readRecord(*card, 0x20, 1, 32);
    CHECK_EQ(read_before_write, original_record);

    const Bytes new_record = fixedRecord("TICKET-RECORD-NEW", 32);
    session.updateRecord(*card, 0x20, 1, new_record);

    // Dirty staged write must not be observable through a later Read Record.
    const Bytes read_during_session = session.readRecord(*card, 0x20, 1, 32);
    CHECK_EQ(read_during_session, original_record);

    session.decreaseRecord(*card, 0x21, 1, 250);
    const Bytes appended_record = fixedRecord("APPENDED-TICKET", 32);
    session.appendRecord(*card, 0x22, appended_record);

    CHECK_EQ(session.transactions().size(), 3U);
    CHECK_EQ(card->stagedMutationCount(), 3U);
    CHECK_EQ(card->committedStore().readRecord(0x20, 1), original_record);
    CHECK_EQ(card->committedStore().readRecord(0x21, 1), beU32(1000));
    CHECK(!card->committedStore().hasRecord(0x22, 1));

    const CloseSessionResult close = session.close(*card);
    CHECK_EQ(close.authenticated_exchange_count, 5U);
    CHECK_EQ(close.staged_write_count, 3U);
    CHECK_EQ(close.card_session_mac.size(), 16U);
    CHECK_EQ(session.state(), SessionState::Committed);
    CHECK(session.cryptoDestroyed());
    CHECK(!card->secureSessionOpen());

    CHECK_EQ(card->committedStore().readRecord(0x20, 1), new_record);
    CHECK_EQ(card->committedStore().readRecord(0x21, 1), beU32(750));
    CHECK_EQ(card->committedStore().readRecord(0x22, 1), appended_record);
}

TEST(abort_rolls_back_host_buffer_and_card_shadow) {
    auto card = std::make_unique<CalypsoCardEmulator>(createCardConfig());
    ReplayGuard guard;
    SecureSession session(createCredentials(), &guard, constantRng(testSamChallenge()));
    session.open(*card, createOpenOptions());

    const Bytes original_record = card->committedStore().readRecord(0x20, 1);
    session.updateRecord(*card, 0x20, 1, fixedRecord("SHOULD-ROLL-BACK", 32));
    session.decreaseRecord(*card, 0x21, 1, 123);
    CHECK_EQ(session.transactions().size(), 2U);

    session.abort(*card, "operator cancelled");

    CHECK_EQ(session.state(), SessionState::RolledBack);
    CHECK(session.cryptoDestroyed());
    CHECK_EQ(session.transactions().size(), 0U);
    CHECK_EQ(card->stagedMutationCount(), 0U);
    CHECK(!card->secureSessionOpen());
    CHECK_EQ(card->committedStore().readRecord(0x20, 1), original_record);
    CHECK_EQ(card->committedStore().readRecord(0x21, 1), beU32(1000));

    session.abort(*card);
    CHECK_THROWS_CODE(session.close(*card), ErrorCode::SessionNotOpen);
}

TEST(semantic_failure_automatically_aborts_and_rolls_back) {
    auto card = std::make_unique<CalypsoCardEmulator>(createCardConfig());
    ReplayGuard guard;
    SecureSession session(createCredentials(), &guard, constantRng(testSamChallenge()));
    session.open(*card, createOpenOptions());

    const Bytes original_record = card->committedStore().readRecord(0x20, 1);
    session.updateRecord(*card, 0x20, 1, fixedRecord("AFTER-FAILED-DEBIT", 32));

    CHECK_THROWS_CODE(session.decreaseRecord(*card, 0x21, 1, 1001), ErrorCode::BadStatusWord);

    CHECK_EQ(session.state(), SessionState::RolledBack);
    CHECK(session.cryptoDestroyed());
    CHECK_EQ(session.transactions().size(), 0U);
    CHECK_EQ(card->stagedMutationCount(), 0U);
    CHECK(!card->secureSessionOpen());
    CHECK_EQ(card->committedStore().readRecord(0x20, 1), original_record);
    CHECK_EQ(card->committedStore().readRecord(0x21, 1), beU32(1000));
}

TEST(replay_historical_challenge_is_rejected_by_host_guard) {
    auto first_card = std::make_unique<CalypsoCardEmulator>(createCardConfig());
    auto second_card = std::make_unique<CalypsoCardEmulator>(createCardConfig());
    ReplayGuard host_guard;

    SecureSession first(createCredentials(), &host_guard, constantRng(testSamChallenge()));
    first.open(*first_card, createOpenOptions());
    first.close(*first_card);
    CHECK_EQ(host_guard.openNonceCount(), 1U);

    SecureSession second(createCredentials(), &host_guard, constantRng(testSamChallenge()));
    CHECK_THROWS_CODE(second.open(*second_card, createOpenOptions()), ErrorCode::ReplayDetected);
    CHECK_EQ(second.state(), SessionState::RolledBack);
    CHECK(!second_card->secureSessionOpen());
}

TEST(alternative_kif_kvc_participate_in_session_derivation) {
    auto card = std::make_unique<CalypsoCardEmulator>(createCardConfig());
    ReplayGuard guard;
    SecureSession session(createCredentials(), &guard, constantRng(testSamChallenge()));

    OpenSessionOptions options = createOpenOptions();
    options.kif = 0x02;
    options.kvc = 0x03;

    const OpenSessionResult open = session.open(*card, options);
    CHECK_EQ(open.kif, Byte{0x02});
    CHECK_EQ(open.kvc, Byte{0x03});

    session.updateRecord(*card, 0x20, 2, fixedRecord("KIF2-KVC3-RECORD", 32));
    const CloseSessionResult close = session.close(*card);
    CHECK_EQ(close.card_session_mac.size(), 16U);
    CHECK_EQ(card->committedStore().readRecord(0x20, 2),
             fixedRecord("KIF2-KVC3-RECORD", 32));
}

TEST(wrong_card_key_open_mac_fails_and_session_is_destroyed) {
    CardEmulatorConfig config = createCardConfig();
    config.card_key = Key16{};
    auto card = std::make_unique<CalypsoCardEmulator>(std::move(config));
    ReplayGuard guard;
    SecureSession session(createCredentials(), &guard, constantRng(testSamChallenge()));

    CHECK_THROWS_CODE(session.open(*card, createOpenOptions()), ErrorCode::AuthenticationFailed);
    CHECK_EQ(session.state(), SessionState::RolledBack);
    CHECK(session.cryptoDestroyed());
    CHECK(!card->secureSessionOpen());
}
