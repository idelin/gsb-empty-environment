#include "ble_smp/smp_crypto.hpp"

#include "ble_smp/aes_cmac.hpp"

#include <cstring>

namespace ble_smp::smp_crypto {
namespace {

const Bytes16 kF5Salt = {
    0x6CU, 0x88U, 0x83U, 0x91U, 0xAAU, 0xF5U, 0xA5U, 0x38U,
    0x60U, 0x37U, 0x0BU, 0xDBU, 0x5AU, 0x60U, 0x83U, 0xBEU
};

const std::array<std::uint8_t, 4> kBtle = {0x62U, 0x74U, 0x6CU, 0x65U};
const std::array<std::uint8_t, 2> kLength256BigEndian = {0x01U, 0x00U};

void appendBytes(std::uint8_t *destination, const std::uint8_t *source, std::size_t length) {
    std::memcpy(destination, source, length);
}

} // namespace

bool f4(const Bytes32 &uPublicKeyXWire, const Bytes32 &vPublicKeyXWire,
        const Bytes16 &xRandomWire, std::uint8_t z, Bytes16 &confirmWire) {
    const Bytes32 uBigEndian = reversedBytes(uPublicKeyXWire);
    const Bytes32 vBigEndian = reversedBytes(vPublicKeyXWire);
    const Bytes16 xBigEndian = reversedBytes(xRandomWire);

    std::array<std::uint8_t, 65> message{};
    appendBytes(message.data(), uBigEndian.data(), uBigEndian.size());
    appendBytes(message.data() + 32, vBigEndian.data(), vBigEndian.size());
    message[64] = z;

    Bytes16 confirmBigEndian{};
    if (!aesCmac(xBigEndian, message, confirmBigEndian)) {
        return false;
    }
    confirmWire = reversedBytes(confirmBigEndian);
    return true;
}

bool f5(const Bytes32 &dhKeyWire, const Bytes16 &n1Wire, const Bytes16 &n2Wire,
        const AddressParameter &a1Wire, const AddressParameter &a2Wire, F5Keys &keysWire) {
    const Bytes32 wBigEndian = reversedBytes(dhKeyWire);
    const Bytes16 n1BigEndian = reversedBytes(n1Wire);
    const Bytes16 n2BigEndian = reversedBytes(n2Wire);
    const AddressParameter a1BigEndian = reversedBytes(a1Wire);
    const AddressParameter a2BigEndian = reversedBytes(a2Wire);

    Bytes16 tBigEndian{};
    if (!aesCmac(kF5Salt, wBigEndian, tBigEndian)) {
        return false;
    }

    std::array<std::uint8_t, 53> message{};
    appendBytes(message.data() + 1, kBtle.data(), kBtle.size());
    appendBytes(message.data() + 5, n1BigEndian.data(), n1BigEndian.size());
    appendBytes(message.data() + 21, n2BigEndian.data(), n2BigEndian.size());
    appendBytes(message.data() + 37, a1BigEndian.data(), a1BigEndian.size());
    appendBytes(message.data() + 44, a2BigEndian.data(), a2BigEndian.size());
    appendBytes(message.data() + 51, kLength256BigEndian.data(),
                kLength256BigEndian.size());

    message[0] = 0x00U;
    Bytes16 macKeyBigEndian{};
    if (!aesCmac(tBigEndian, message, macKeyBigEndian)) {
        return false;
    }

    message[0] = 0x01U;
    Bytes16 ltkBigEndian{};
    if (!aesCmac(tBigEndian, message, ltkBigEndian)) {
        return false;
    }

    keysWire.macKey = reversedBytes(macKeyBigEndian);
    keysWire.ltk = reversedBytes(ltkBigEndian);
    return true;
}

bool f6(const Bytes16 &macKeyWire, const Bytes16 &n1Wire, const Bytes16 &n2Wire,
        const Bytes16 &rWire, const IoCapabilitiesOctets &ioCapabilities,
        const AddressParameter &a1Wire, const AddressParameter &a2Wire,
        Bytes16 &checkWire) {
    const Bytes16 keyBigEndian = reversedBytes(macKeyWire);
    const Bytes16 n1BigEndian = reversedBytes(n1Wire);
    const Bytes16 n2BigEndian = reversedBytes(n2Wire);
    const Bytes16 rBigEndian = reversedBytes(rWire);
    const AddressParameter a1BigEndian = reversedBytes(a1Wire);
    const AddressParameter a2BigEndian = reversedBytes(a2Wire);

    std::array<std::uint8_t, 65> message{};
    appendBytes(message.data(), n1BigEndian.data(), n1BigEndian.size());
    appendBytes(message.data() + 16, n2BigEndian.data(), n2BigEndian.size());
    appendBytes(message.data() + 32, rBigEndian.data(), rBigEndian.size());
    appendBytes(message.data() + 48, ioCapabilities.data(), ioCapabilities.size());
    appendBytes(message.data() + 51, a1BigEndian.data(), a1BigEndian.size());
    appendBytes(message.data() + 58, a2BigEndian.data(), a2BigEndian.size());

    Bytes16 checkBigEndian{};
    if (!aesCmac(keyBigEndian, message, checkBigEndian)) {
        return false;
    }
    checkWire = reversedBytes(checkBigEndian);
    return true;
}

std::uint32_t g2(const Bytes32 &uPublicKeyXWire, const Bytes32 &vPublicKeyXWire,
                 const Bytes16 &xRandomWire, const Bytes16 &yRandomWire) {
    const Bytes32 uBigEndian = reversedBytes(uPublicKeyXWire);
    const Bytes32 vBigEndian = reversedBytes(vPublicKeyXWire);
    const Bytes16 xBigEndian = reversedBytes(xRandomWire);
    const Bytes16 yBigEndian = reversedBytes(yRandomWire);

    std::array<std::uint8_t, 80> message{};
    appendBytes(message.data(), uBigEndian.data(), uBigEndian.size());
    appendBytes(message.data() + 32, vBigEndian.data(), vBigEndian.size());
    appendBytes(message.data() + 64, yBigEndian.data(), yBigEndian.size());

    Bytes16 mac{};
    if (!aesCmac(xBigEndian, message, mac)) {
        return 0;
    }

    std::uint32_t value = 0;
    for (std::size_t index = 12; index < 16; ++index) {
        value = static_cast<std::uint32_t>((value << 8) | mac[index]);
    }
    return value;
}

std::uint32_t numericComparisonCode(const Bytes32 &initiatorPublicKeyXWire,
                                  const Bytes32 &responderPublicKeyXWire,
                                  const Bytes16 &initiatorRandomWire,
                                  const Bytes16 &responderRandomWire) {
    return g2(initiatorPublicKeyXWire, responderPublicKeyXWire,
              initiatorRandomWire, responderRandomWire) % 1000000U;
}

std::array<char, 7> formatNumericComparison(std::uint32_t code) {
    std::array<char, 7> text{};
    std::uint32_t value = code % 1000000U;
    for (int index = 5; index >= 0; --index) {
        text[static_cast<std::size_t>(index)] = static_cast<char>('0' + value % 10U);
        value /= 10U;
    }
    text[6] = '\0';
    return text;
}

} // namespace ble_smp::smp_crypto
