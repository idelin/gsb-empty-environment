#include "jpake/jpake.hpp"

#include <iomanip>
#include <iostream>
#include <sstream>

namespace {

std::string to_hex(const jpake::Bytes& data) {
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (std::uint8_t byte : data) {
        output << std::setw(2) << static_cast<unsigned>(byte);
    }
    return output.str();
}

jpake::SessionConfig make_config(const std::string& local_id, const std::string& peer_id,
                                 const std::string& password, jpake::Role role) {
    jpake::SessionConfig config;
    config.local_id = local_id;
    config.peer_id = peer_id;
    config.password = password;
    config.role = role;
    return config;
}

}  // namespace

int main() {
    try {
        jpake::Session alice(make_config("device-A", "device-B",
                                           "near-field-provisioning-passphrase",
                                           jpake::Role::Initiator));
        jpake::Session bob(make_config("device-B", "device-A",
                                       "near-field-provisioning-passphrase",
                                       jpake::Role::Responder));

        const jpake::Bytes alice_round1 = alice.create_round1();
        const jpake::Bytes bob_round1 = bob.create_round1();
        alice.receive_round1(bob_round1);
        bob.receive_round1(alice_round1);

        const jpake::Bytes alice_round2 = alice.create_round2();
        const jpake::Bytes bob_round2 = bob.create_round2();
        alice.receive_round2(bob_round2);
        bob.receive_round2(alice_round2);

        const jpake::Bytes alice_confirmation = alice.create_confirmation();
        const jpake::Bytes bob_confirmation = bob.create_confirmation();
        alice.receive_confirmation(bob_confirmation);
        bob.receive_confirmation(alice_confirmation);

        const jpake::Sha256Digest alice_key = alice.session_key();
        const jpake::Sha256Digest bob_key = bob.session_key();
        const jpake::Bytes alice_key_bytes(alice_key.begin(), alice_key.end());
        const jpake::Bytes bob_key_bytes(bob_key.begin(), bob_key.end());

        std::cout << "J-PAKE P-256 mutual authentication completed\n";
        std::cout << "Alice session key: " << to_hex(alice_key_bytes) << '\n';
        std::cout << "Bob   session key: " << to_hex(bob_key_bytes) << '\n';
        return alice_key_bytes == bob_key_bytes ? 0 : 1;
    } catch (const jpake::JpakeError& error) {
        std::cerr << "J-PAKE failure [" << jpake::error_code_name(error.code())
                  << "]: " << error.what() << '\n';
        return 1;
    }
}
