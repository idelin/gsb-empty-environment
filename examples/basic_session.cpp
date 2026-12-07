#include <algorithm>
#include <iostream>

#include "calypso/card_emulator.hpp"
#include "calypso/diversification.hpp"
#include "calypso/record_store.hpp"
#include "calypso/session.hpp"

using namespace calypso;

int main() {
    Key16 master_key{};
    const Bytes master_hex = hexDecode("00112233445566778899aabbccddeeff");
    std::copy(master_hex.begin(), master_hex.end(), master_key.begin());

    const Bytes card_serial = hexDecode("0102030405060708");
    const Key16 card_key = diversifyCardKey(master_key, card_serial);

    RecordStore store;
    store.defineFixedFile(0x20, 32, 4);
    store.putRecord(0x20, 1, fixedRecord("GATE-TICKET-0001", 32));
    store.defineFixedFile(0x21, 4, 1);
    store.putRecord(0x21, 1, beU32(1000));

    CardEmulatorConfig card_config;
    card_config.serial = card_serial;
    card_config.card_key = card_key;
    card_config.store = std::move(store);
    card_config.challenge_rng = [](std::size_t) {
        return hexDecode("1011121314151617");
    };

    CalypsoCardEmulator card(std::move(card_config));
    ReplayGuard replay_guard;

    SecureSession host(SamCredentials{master_key, 0x01, 0x01}, &replay_guard,
                      [](std::size_t) { return hexDecode("2021222324252627"); });

    OpenSessionOptions options;
    options.card_serial = card_serial;
    options.kif = 0x01;
    options.kvc = 0x01;
    options.sam_challenge = hexDecode("2021222324252627");

    const OpenSessionResult opened = host.open(card, options);
    const Bytes ticket = host.readRecord(card, 0x20, 1, 32);
    std::cout << "opened chain=" << opened.ratchet_chain_hex << '\n';
    std::cout << "ticket_hex=" << hexEncode(ticket) << '\n';

    host.updateRecord(card, 0x20, 1, fixedRecord("GATE-TICKET-USED", 32));
    host.decreaseRecord(card, 0x21, 1, 250);

    const CloseSessionResult closed = host.close(card);
    const Bytes balance_record = card.committedStore().readRecord(0x21, 1);
    std::cout << "exchanges=" << closed.authenticated_exchange_count
              << " card_mac=" << hexEncode(closed.card_session_mac) << '\n';
    std::cout << "committed_balance=" << readBeU32(balance_record.data()) << '\n';
    return 0;
}
