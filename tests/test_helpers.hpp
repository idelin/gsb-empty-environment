#pragma once

#include <functional>
#include <memory>
#include <utility>

#include "calypso/card_emulator.hpp"
#include "calypso/diversification.hpp"
#include "calypso/session.hpp"

#include "test_framework.hpp"

namespace calypso_test {

using namespace calypso;

inline Key16 testMasterKey() {
    const Bytes bytes = hexDecode("00112233445566778899aabbccddeeff");
    Key16 key{};
    std::copy(bytes.begin(), bytes.end(), key.begin());
    return key;
}

inline Bytes testSerial() {
    return hexDecode("0102030405060708");
}

inline Key16 testCardKey() {
    return diversifyCardKey(testMasterKey(), testSerial());
}

inline Bytes testCardChallenge() {
    return hexDecode("1011121314151617");
}

inline Bytes testSamChallenge() {
    return hexDecode("2021222324252627");
}

inline RngFunction constantRng(const Bytes& value) {
    return [value](std::size_t requested) -> Bytes {
        if (requested != value.size()) {
            throw std::runtime_error("constant test RNG requested an unexpected length");
        }
        return value;
    };
}

inline RecordStore createTicketStore() {
    RecordStore store;
    store.defineFixedFile(0x20, 32, 4);
    store.putRecord(0x20, 1, fixedRecord("TICKET-RECORD-0001", 32));
    store.putRecord(0x20, 2, fixedRecord("TICKET-RECORD-0002", 32));

    store.defineFixedFile(0x21, 4, 1);
    store.putRecord(0x21, 1, beU32(1000));

    store.defineFixedFile(0x22, 32, 3);
    return store;
}

inline CardEmulatorConfig createCardConfig(RecordStore store = createTicketStore()) {
    CardEmulatorConfig config;
    config.serial = testSerial();
    config.card_key = testCardKey();
    config.store = std::move(store);
    config.challenge_rng = constantRng(testCardChallenge());
    return config;
}

inline OpenSessionOptions createOpenOptions() {
    OpenSessionOptions options;
    options.card_serial = testSerial();
    options.kif = 0x01;
    options.kvc = 0x01;
    options.sam_challenge = testSamChallenge();
    return options;
}

inline SamCredentials createCredentials() {
    return SamCredentials{testMasterKey(), 0x01, 0x01};
}

class MutatingTransport : public IApduTransport {
public:
    IApduTransport& target;
    std::function<Bytes(const Bytes&)> mutateCommand;
    std::function<Bytes(const Bytes&)> mutateResponse;
    int call_count = 0;
    Bytes last_command;
    Bytes last_response;

    explicit MutatingTransport(IApduTransport& targetRef) : target(targetRef) {}

    Bytes transceive(const Bytes& command_apdu) override {
        ++call_count;
        last_command = command_apdu;
        const Bytes wire_command = mutateCommand ? mutateCommand(command_apdu) : command_apdu;
        Bytes response = target.transceive(wire_command);
        last_response = response;
        return mutateResponse ? mutateResponse(response) : response;
    }
};

class DropNthTransport : public IApduTransport {
public:
    IApduTransport& target;
    int dropped_call;
    int call_count = 0;

    DropNthTransport(IApduTransport& targetRef, int droppedCall)
        : target(targetRef), dropped_call(droppedCall) {}

    Bytes transceive(const Bytes& command_apdu) override {
        ++call_count;
        if (call_count == dropped_call) {
            return ResponseApdu{{}, Sw::kOk}.encode();
        }
        return target.transceive(command_apdu);
    }
};

class TruncateResponseTransport : public IApduTransport {
public:
    IApduTransport& target;
    std::size_t keep_bytes;
    int call_count = 0;

    TruncateResponseTransport(IApduTransport& targetRef, std::size_t keepBytes)
        : target(targetRef), keep_bytes(keepBytes) {}

    Bytes transceive(const Bytes& command_apdu) override {
        ++call_count;
        const Bytes response = target.transceive(command_apdu);
        if (response.size() <= keep_bytes) return response;
        return Bytes(response.begin(), response.begin() + static_cast<std::ptrdiff_t>(keep_bytes));
    }
};

}  // namespace calypso_test
