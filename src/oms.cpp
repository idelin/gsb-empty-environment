#include "wmbus/oms.hpp"

#include "wmbus/aes128.hpp"
#include "wmbus/cmac.hpp"

#include <algorithm>

namespace wmbus {

namespace {

constexpr Byte kZeroIv[16] = {0, 0, 0, 0, 0, 0, 0, 0,
                              0, 0, 0, 0, 0, 0, 0, 0};

Bytes buildMode7DerivationInput(Byte constant, const DeviceAddress& address,
                               std::uint32_t mcr) {
    Bytes input;
    input.reserve(1 + 4 + 4 + 2);
    input.push_back(constant);
    appendBe32(input, mcr);
    const auto deviceId = address.deviceId();
    appendBytes(input, deviceId.data(), deviceId.size());
    appendBytes(input, address.m.data(), address.m.size());
    return input;
}

Result<Bytes> wrapMarkerAndPad(ByteView applicationPayload) {
    Bytes body;
    body.reserve(kMode5MarkerLength + applicationPayload.size() + kAesBlockSize);
    body.push_back(kMode5Marker0);
    body.push_back(kMode5Marker1);
    appendBytes(body, applicationPayload.data(), applicationPayload.size());
    return Result<Bytes>(padAesBlocks(ByteView(body)));
}

Result<Bytes> checkMarkerAndStrip(ByteView unpadded) {
    if (unpadded.size() < kMode5MarkerLength ||
        unpadded[0] != kMode5Marker0 || unpadded[1] != kMode5Marker1) {
        return Err::BadMarker;
    }
    return Result<Bytes>(Bytes(unpadded.begin() + kMode5MarkerLength,
                               unpadded.end()));
}

} // namespace

Bytes buildMode5Iv(const DeviceAddress& address, Byte accessNumber) {
    Bytes iv(kAesBlockSize, 0);
    iv[0] = address.m[0];
    iv[1] = address.m[1];
    for (std::size_t i = 0; i < address.a.size(); ++i) {
        iv[2 + i] = address.a[i];
    }
    iv[8] = accessNumber;
    // iv[9..15] remain zero: zero padding of M||A||ACC to one AES block.
    return iv;
}

Bytes padAesBlocks(ByteView plaintext) {
    const std::size_t paddingLength =
        kAesBlockSize - (plaintext.size() % kAesBlockSize);
    Bytes padded;
    padded.reserve(plaintext.size() + paddingLength);
    appendBytes(padded, plaintext.data(), plaintext.size());
    padded.insert(padded.end(), paddingLength,
                  static_cast<Byte>(paddingLength));
    return padded;
}

Result<Bytes> unpadAesBlocks(ByteView padded) {
    if (padded.size() == 0 || (padded.size() % kAesBlockSize) != 0) {
        return Err::BadPadding;
    }
    const Byte paddingLength = padded[padded.size() - 1];
    if (paddingLength == 0 || paddingLength > kAesBlockSize ||
        static_cast<std::size_t>(paddingLength) > padded.size()) {
        return Err::BadPadding;
    }
    for (std::size_t i = padded.size() - paddingLength; i < padded.size(); ++i) {
        if (padded[i] != paddingLength) {
            return Err::BadPadding;
        }
    }
    return Result<Bytes>(
        Bytes(padded.begin(), padded.end() - static_cast<std::ptrdiff_t>(paddingLength)));
}

Result<Mode7Keys> deriveMode7Keys(const Bytes& masterKey16,
                                const DeviceAddress& address,
                                std::uint32_t mcr) {
    if (masterKey16.size() != 16) {
        return Err::BadKeyLength;
    }
    Mode7Keys keys;
    const Bytes encInput = buildMode7DerivationInput(0x00, address, mcr);
    const Bytes macInput = buildMode7DerivationInput(0x01, address, mcr);
    keys.kEnc = aesCmac(masterKey16, encInput);
    keys.kMac = aesCmac(masterKey16, macInput);
    if (keys.kEnc.size() != 16 || keys.kMac.size() != 16) {
        return Err::CryptoFailure;
    }
    return Result<Mode7Keys>(std::move(keys));
}

Bytes computeMode7Mac(const Bytes& kMac16, ByteView ciphertext) {
    Bytes fullMac = aesCmac(kMac16, ciphertext);
    if (fullMac.size() != 16) {
        return Bytes();
    }
    return Bytes(fullMac.begin(),
                 fullMac.begin() + static_cast<std::ptrdiff_t>(kMacTruncatedLength));
}

Result<Bytes> sealMode5(const Bytes& masterKey16, const DeviceAddress& address,
                        Byte accessNumber, ByteView applicationPayload) {
    if (masterKey16.size() != 16) {
        return Err::BadKeyLength;
    }
    Result<Bytes> body = wrapMarkerAndPad(applicationPayload);
    if (!body.ok()) {
        return body.error();
    }
    const Bytes iv = buildMode5Iv(address, accessNumber);
    Bytes ciphertext = aesCbcEncrypt(masterKey16, iv, ByteView(*body));
    if (ciphertext.empty()) {
        return Err::CryptoFailure;
    }
    return Result<Bytes>(std::move(ciphertext));
}

Result<Bytes> openMode5(const Bytes& masterKey16, const DeviceAddress& address,
                       Byte accessNumber, ByteView ciphertext) {
    if (masterKey16.size() != 16) {
        return Err::BadKeyLength;
    }
    if (ciphertext.empty() || (ciphertext.size() % kAesBlockSize) != 0) {
        return Err::LengthMismatch;
    }
    const Bytes iv = buildMode5Iv(address, accessNumber);
    Bytes plaintext = aesCbcDecrypt(masterKey16, iv, ciphertext);
    if (plaintext.empty()) {
        return Err::CryptoFailure;
    }
    Result<Bytes> unpadded = unpadAesBlocks(ByteView(plaintext));
    if (!unpadded.ok()) {
        return unpadded.error();
    }
    return checkMarkerAndStrip(ByteView(*unpadded));
}

Result<Mode7Sealed> sealMode7(const Bytes& masterKey16,
                              const DeviceAddress& address,
                              std::uint32_t mcr,
                              ByteView applicationPayload) {
    Result<Mode7Keys> keys = deriveMode7Keys(masterKey16, address, mcr);
    if (!keys.ok()) {
        return keys.error();
    }
    Result<Bytes> body = wrapMarkerAndPad(applicationPayload);
    if (!body.ok()) {
        return body.error();
    }
    Bytes ciphertext = aesCbcEncrypt(keys->kEnc, kZeroIv, ByteView(*body));
    if (ciphertext.empty()) {
        return Err::CryptoFailure;
    }
    Mode7Sealed sealed;
    sealed.ciphertext = std::move(ciphertext);
    sealed.mac = computeMode7Mac(keys->kMac, ByteView(sealed.ciphertext));
    sealed.keys = std::move(*keys);
    if (sealed.mac.size() != kMacTruncatedLength) {
        return Err::CryptoFailure;
    }
    return Result<Mode7Sealed>(std::move(sealed));
}

Result<Bytes> openMode7(const Bytes& masterKey16, const DeviceAddress& address,
                        std::uint32_t mcr, ByteView ciphertext, ByteView mac8) {
    if (masterKey16.size() != 16) {
        return Err::BadKeyLength;
    }
    if (ciphertext.empty() || (ciphertext.size() % kAesBlockSize) != 0) {
        return Err::LengthMismatch;
    }
    if (mac8.size() != kMacTruncatedLength) {
        return Err::BadMac;
    }

    Result<Mode7Keys> keys = deriveMode7Keys(masterKey16, address, mcr);
    if (!keys.ok()) {
        return keys.error();
    }

    const Bytes expectedMac = computeMode7Mac(keys->kMac, ciphertext);
    if (expectedMac.size() != kMacTruncatedLength ||
        !constantTimeEqual(ByteView(expectedMac), mac8)) {
        return Err::BadMac;
    }

    Bytes plaintext = aesCbcDecrypt(keys->kEnc, kZeroIv, ciphertext);
    if (plaintext.empty()) {
        return Err::CryptoFailure;
    }
    Result<Bytes> unpadded = unpadAesBlocks(ByteView(plaintext));
    if (!unpadded.ok()) {
        return unpadded.error();
    }
    return checkMarkerAndStrip(ByteView(*unpadded));
}

} // namespace wmbus
