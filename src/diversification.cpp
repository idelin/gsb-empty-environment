#include "calypso/diversification.hpp"

#include <cstring>

#include "calypso/crypto.hpp"

namespace calypso {

namespace {

Bytes labelBytes(const char* label) {
    return Bytes(reinterpret_cast<const Byte*>(label),
                 reinterpret_cast<const Byte*>(label) + std::strlen(label));
}

void append(Bytes& output, const Bytes& input) {
    output.insert(output.end(), input.begin(), input.end());
}

}  // namespace

Key16 diversifyCardKey(const Key16& master_key, const Bytes& card_serial) {
    if (card_serial.size() != 8) {
        throw CalypsoError(ErrorCode::InvalidArgument, "Calypso card serial must be exactly 8 bytes");
    }

    Bytes material = labelBytes("CALYPSO/CEN-EN-1545/REV3.1/AES-128/CARD-DIVERSIFICATION/v1");
    material.push_back(0x01);
    append(material, card_serial);

    const Key16 zero_iv{};
    const Bytes ciphertext = aesCbcEncrypt(master_key, zero_iv, material, true);
    if (ciphertext.size() < 16) {
        throw CalypsoError(ErrorCode::CryptoError, "card key diversification produced no block");
    }

    Key16 card_key{};
    std::copy(ciphertext.end() - 16, ciphertext.end(), card_key.begin());
    return card_key;
}

Key16 deriveSessionKey(const Key16& card_key, const Bytes& card_challenge,
                       const Bytes& sam_challenge, Byte kif, Byte kvc) {
    if (card_challenge.size() != 8 || sam_challenge.size() != 8) {
        throw CalypsoError(ErrorCode::InvalidArgument, "Open Secure Session challenges must be 8 bytes");
    }

    Bytes message = labelBytes("CALYPSO/CEN-EN-1545/REV3.1/AES-128/SESSION-KEY-DERIVATION/v1");
    message.push_back(0x02);
    append(message, card_challenge);
    append(message, sam_challenge);
    message.push_back(kif);
    message.push_back(kvc);
    return aesCmac(card_key, message);
}

Key16 computeOpenSessionMac(const Key16& card_key, const Bytes& open_command_wire,
                            const Bytes& open_response_prefix) {
    Bytes message = labelBytes("CALYPSO/OPEN-SECURE-SESSION/AUTHENTICATION-MAC/v1");
    append(message, open_command_wire);
    append(message, open_response_prefix);
    return aesCmac(card_key, message);
}

Bytes buildOpenResponsePrefix(const Bytes& card_challenge, Byte kif, Byte kvc) {
    Bytes prefix;
    prefix.reserve(card_challenge.size() + 2);
    append(prefix, card_challenge);
    prefix.push_back(kif);
    prefix.push_back(kvc);
    return prefix;
}

}  // namespace calypso
