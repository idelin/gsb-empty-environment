#include <vector>

#include "calypso/apdu.hpp"
#include "calypso/ratchet.hpp"

#include "test_framework.hpp"

using namespace calypso;

namespace {

Key16 ratchetKey() {
    const Bytes bytes = hexDecode("778899aabbccddeeff00112233445566");
    Key16 key{};
    std::copy(bytes.begin(), bytes.end(), key.begin());
    return key;
}

Bytes readCommand(Byte record) {
    CommandApdu command;
    command.ins = Ins::kReadRecord;
    command.p1 = record;
    command.p2 = 0x20;
    command.le = 32;
    return command.encode();
}

Bytes readResponse(Byte fill) {
    return ResponseApdu{Bytes(32, fill), Sw::kOk}.encode();
}

Bytes updateCommand(Byte value) {
    CommandApdu command;
    command.ins = Ins::kUpdateRecord;
    command.p1 = 1;
    command.p2 = 0x20;
    command.data = Bytes(32, value);
    return command.encode();
}

Bytes emptySuccessResponse() {
    return ResponseApdu{{}, Sw::kOk}.encode();
}

}  // namespace

TEST(ratchet_same_wire_sequence_produces_same_chain) {
    const Key16 key = ratchetKey();
    const Bytes binding = hexDecode("a5a5a5a5");

    SessionRatchet first(key, binding);
    SessionRatchet second(key, binding);

    const std::vector<std::pair<Bytes, Bytes>> exchanges = {
        {readCommand(1), readResponse(0x41)},
        {updateCommand(0x01), emptySuccessResponse()},
        {readCommand(2), readResponse(0x42)},
    };

    for (const auto& [command, response] : exchanges) {
        first.observeExchange(command, response);
        second.observeExchange(command, response);
        CHECK(constantTimeEqual(first.chain(), second.chain()));
        CHECK_EQ(first.exchangeCount(), second.exchangeCount());
    }

    CHECK_EQ(first.exchangeCount(), 3U);
    CHECK_EQ(first.chainHex().size(), 32U);
}

TEST(ratchet_detects_tamper_delete_and_reorder) {
    const Key16 key = ratchetKey();
    const Bytes binding = hexDecode("12345678");

    SessionRatchet reference(key, binding);
    const Bytes command1 = readCommand(1);
    const Bytes response1 = readResponse(0x41);
    const Bytes command2 = updateCommand(0x01);
    const Bytes response2 = emptySuccessResponse();
    const Bytes command3 = readCommand(2);
    const Bytes response3 = readResponse(0x42);

    reference.observeExchange(command1, response1);
    reference.observeExchange(command2, response2);
    reference.observeExchange(command3, response3);
    const Key16 reference_chain = reference.chain();

    SessionRatchet tampered(key, binding);
    Bytes tampered_command = command2;
    tampered_command[5] ^= 0x01;
    tampered.observeExchange(command1, response1);
    tampered.observeExchange(tampered_command, response2);
    tampered.observeExchange(command3, response3);
    CHECK(!constantTimeEqual(tampered.chain(), reference_chain));

    SessionRatchet deleted(key, binding);
    deleted.observeExchange(command1, response1);
    deleted.observeExchange(command3, response3);
    CHECK(!constantTimeEqual(deleted.chain(), reference_chain));

    SessionRatchet inserted(key, binding);
    inserted.observeExchange(command1, response1);
    inserted.observeExchange(readCommand(9), readResponse(0x99));
    inserted.observeExchange(command2, response2);
    inserted.observeExchange(command3, response3);
    CHECK(!constantTimeEqual(inserted.chain(), reference_chain));

    SessionRatchet reordered(key, binding);
    reordered.observeExchange(command1, response1);
    reordered.observeExchange(command3, response3);
    reordered.observeExchange(command2, response2);
    CHECK(!constantTimeEqual(reordered.chain(), reference_chain));

    SessionRatchet response_tampered(key, binding);
    Bytes tampered_response = response1;
    tampered_response[0] ^= 0x01;
    response_tampered.observeExchange(command1, tampered_response);
    response_tampered.observeExchange(command2, response2);
    response_tampered.observeExchange(command3, response3);
    CHECK(!constantTimeEqual(response_tampered.chain(), reference_chain));
}

TEST(ratchet_close_macs_bind_final_chain_and_close_frame) {
    const Key16 key = ratchetKey();
    SessionRatchet ratchet(key, Bytes{0x01, 0x02});
    ratchet.observeExchange(readCommand(1), readResponse(0x41));
    ratchet.observeExchange(updateCommand(0x02), emptySuccessResponse());

    const Key16 sam_mac = ratchet.samCloseMac(0x80, Ins::kCloseSecureSession, 0x00, 0x00);
    CommandApdu close_command;
    close_command.ins = Ins::kCloseSecureSession;
    close_command.data = Bytes(sam_mac.begin(), sam_mac.end());
    const Bytes close_frame = close_command.encode();

    CHECK(ratchet.verifySamCloseMac(sam_mac, 0x80, Ins::kCloseSecureSession, 0x00, 0x00));
    const Key16 wrong_sam_mac{};
    CHECK(!ratchet.verifySamCloseMac(wrong_sam_mac, 0x80, Ins::kCloseSecureSession, 0x00, 0x00));

    const Key16 card_mac = ratchet.cardCloseMac(sam_mac, close_frame);
    CHECK(ratchet.verifyCardCloseMac(card_mac, sam_mac, close_frame));

    Bytes tampered_close = close_frame;
    tampered_close.push_back(0x00);
    CHECK(!ratchet.verifyCardCloseMac(card_mac, sam_mac, tampered_close));
}

TEST(ratchet_destroy_invalidates_chain) {
    SessionRatchet ratchet(ratchetKey(), Bytes{0x00});
    ratchet.observeExchange(readCommand(1), readResponse(0x41));
    ratchet.destroy();
    CHECK_THROWS_CODE(ratchet.chain(), ErrorCode::SessionClosed);
    CHECK_THROWS_CODE(ratchet.observeExchange(readCommand(1), readResponse(0x41)),
                      ErrorCode::SessionClosed);
}
