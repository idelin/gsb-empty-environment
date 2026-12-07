#include <memory>

#include "calypso/apdu.hpp"

#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace calypso_test;
using namespace calypso;

namespace {

class TruncateMidSessionTransport : public IApduTransport {
public:
    explicit TruncateMidSessionTransport(IApduTransport& targetRef) : target(targetRef) {}

    Bytes transceive(const Bytes& command_apdu) override {
        ++call_count;
        const Bytes response = target.transceive(command_apdu);
        if (call_count >= 2) return Bytes{0x90};
        return response;
    }

    IApduTransport& target;
    int call_count = 0;
};

}  // namespace

TEST(attack_tampered_write_apdu_is_detected_at_close_and_rolls_back) {
    auto card = std::make_unique<CalypsoCardEmulator>(createCardConfig());
    MutatingTransport link(*card);
    link.mutateCommand = [](const Bytes& command) -> Bytes {
        if (command.size() > 6 && command[1] == Ins::kUpdateRecord) {
            Bytes tampered = command;
            tampered[5] ^= 0x01;  // First byte of Update Record data.
            return tampered;
        }
        return command;
    };

    ReplayGuard guard;
    SecureSession session(createCredentials(), &guard, constantRng(testSamChallenge()));
    session.open(link, createOpenOptions());
    session.readRecord(link, 0x20, 1, 32);

    const Bytes original_record = card->committedStore().readRecord(0x20, 1);
    session.updateRecord(link, 0x20, 1, fixedRecord("TICKET-RECORD-NEW", 32));
    session.decreaseRecord(link, 0x21, 1, 100);

    CHECK_THROWS_CODE(session.close(link), ErrorCode::BadStatusWord);
    CHECK_EQ(session.state(), SessionState::RolledBack);
    CHECK(session.cryptoDestroyed());
    CHECK_EQ(session.transactions().size(), 0U);
    CHECK(!card->secureSessionOpen());
    CHECK_EQ(card->committedStore().readRecord(0x20, 1), original_record);
    CHECK_EQ(card->committedStore().readRecord(0x21, 1), beU32(1000));
}

TEST(attack_deleted_write_apdu_breaks_ratchet_and_rolls_back) {
    auto card = std::make_unique<CalypsoCardEmulator>(createCardConfig());
    DropNthTransport link(*card, 3);  // Open=1, Read=2, Update=3.

    ReplayGuard guard;
    SecureSession session(createCredentials(), &guard, constantRng(testSamChallenge()));
    session.open(link, createOpenOptions());
    session.readRecord(link, 0x20, 1, 32);
    session.updateRecord(link, 0x20, 1, fixedRecord("DELETED-UPDATE", 32));
    session.decreaseRecord(link, 0x21, 1, 50);

    CHECK_EQ(link.call_count, 4);
    CHECK_THROWS_CODE(session.close(link), ErrorCode::BadStatusWord);
    CHECK_EQ(session.state(), SessionState::RolledBack);
    CHECK(!card->secureSessionOpen());
    CHECK_EQ(card->committedStore().readRecord(0x20, 1),
             fixedRecord("TICKET-RECORD-0001", 32));
    CHECK_EQ(card->committedStore().readRecord(0x21, 1), beU32(1000));
}

TEST(attack_kif_kvc_downgrade_in_open_response_rejected) {
    auto card = std::make_unique<CalypsoCardEmulator>(createCardConfig());
    MutatingTransport link(*card);
    link.mutateResponse = [](const Bytes& response) -> Bytes {
        if (response.size() == 28) {  // 26-byte Open data + SW1/SW2.
            Bytes downgraded = response;
            downgraded[9] ^= 0x01;  // Returned KVC.
            return downgraded;
        }
        return response;
    };

    ReplayGuard guard;
    SecureSession session(createCredentials(), &guard, constantRng(testSamChallenge()));
    CHECK_THROWS_CODE(session.open(link, createOpenOptions()), ErrorCode::KeyDowngrade);
    CHECK_EQ(session.state(), SessionState::RolledBack);
    CHECK(session.cryptoDestroyed());
    CHECK(!card->secureSessionOpen());
}

TEST(attack_truncated_response_apdu_aborts_session) {
    auto card = std::make_unique<CalypsoCardEmulator>(createCardConfig());
    TruncateMidSessionTransport link(*card);

    ReplayGuard guard;
    SecureSession session(createCredentials(), &guard, constantRng(testSamChallenge()));
    session.open(link, createOpenOptions());

    CHECK_THROWS_CODE(session.readRecord(link, 0x20, 1, 32), ErrorCode::TruncatedApdu);
    CHECK_EQ(session.state(), SessionState::RolledBack);
    CHECK(session.cryptoDestroyed());
    CHECK(!card->secureSessionOpen());
    CHECK_EQ(card->committedStore().readRecord(0x20, 1),
             fixedRecord("TICKET-RECORD-0001", 32));
}

TEST(attack_truncated_command_apdu_returns_length_error_and_rolls_back) {
    auto card = std::make_unique<CalypsoCardEmulator>(createCardConfig());
    MutatingTransport link(*card);
    link.mutateCommand = [](const Bytes& command) -> Bytes {
        if (command.size() > 6 && command[1] == Ins::kUpdateRecord) {
            return Bytes(command.begin(), command.begin() + 6);
        }
        return command;
    };

    ReplayGuard guard;
    SecureSession session(createCredentials(), &guard, constantRng(testSamChallenge()));
    session.open(link, createOpenOptions());

    CHECK_THROWS_CODE(session.updateRecord(link, 0x20, 1, fixedRecord("TRUNCATED", 32)),
                      ErrorCode::BadStatusWord);
    CHECK_EQ(session.state(), SessionState::RolledBack);
    CHECK(!card->secureSessionOpen());
    CHECK_EQ(card->committedStore().readRecord(0x20, 1),
             fixedRecord("TICKET-RECORD-0001", 32));
}

TEST(attack_tampered_card_session_mac_response_is_rejected) {
    auto card = std::make_unique<CalypsoCardEmulator>(createCardConfig());
    MutatingTransport link(*card);
    link.mutateResponse = [](const Bytes& response) -> Bytes {
        if (response.size() == 18) {  // 16-byte Card Session MAC + SW1/SW2.
            Bytes tampered = response;
            tampered[0] ^= 0x01;
            return tampered;
        }
        return response;
    };

    ReplayGuard guard;
    SecureSession session(createCredentials(), &guard, constantRng(testSamChallenge()));
    session.open(link, createOpenOptions());
    session.readRecord(link, 0x20, 1, 32);
    session.updateRecord(link, 0x20, 1, fixedRecord("CLOSE-MAC-TAMPER", 32));
    session.decreaseRecord(link, 0x21, 1, 100);

    CHECK_THROWS_CODE(session.close(link), ErrorCode::TranscriptMismatch);
    CHECK_EQ(session.state(), SessionState::RolledBack);
    CHECK(session.cryptoDestroyed());
    CHECK_EQ(session.transactions().size(), 0U);
    CHECK(!session.active());
}

TEST(replay_close_mac_guard_rejects_duplicate) {
    ReplayGuard guard;
    const Key16 close_mac{};
    guard.checkCloseMac(close_mac);
    CHECK_EQ(guard.closeMacCount(), 1U);
    CHECK_THROWS_CODE(guard.checkCloseMac(close_mac), ErrorCode::ReplayDetected);
    CHECK_EQ(guard.closeMacCount(), 1U);
}

TEST(replayed_historical_close_frame_is_not_accepted_by_card) {
    auto card = std::make_unique<CalypsoCardEmulator>(createCardConfig());
    ReplayGuard guard;
    SecureSession session(createCredentials(), &guard, constantRng(testSamChallenge()));
    session.open(*card, createOpenOptions());
    session.readRecord(*card, 0x20, 1, 32);
    session.close(*card);

    const Bytes historical_close_frame = card->lastCommandFrame();
    const ResponseApdu replay_response = ResponseApdu::decode(card->transceive(historical_close_frame));
    CHECK_EQ(replay_response.sw, Sw::kSecurityStatusNotSatisfied);
    CHECK(!card->secureSessionOpen());
}

