#include "seos/channel.hpp"

#include <cstring>
#include <limits>

namespace seos {

namespace {

constexpr std::uint8_t kSecureMagic[4] = {0x53, 0x4D, 0x53, 0x31};  // "SMS1"

}  // namespace

Bytes ApduHeader::encode() const {
    return Bytes{cla, ins, p1, p2};
}

ApduHeader ApduHeader::fromBytes(const std::uint8_t* p) {
    return ApduHeader{p[0], p[1], p[2], p[3]};
}

Bytes encodeSecureMessage(const SecureMessage& message) {
    if (message.dataObject.size() > 0xFFFFU || message.mac.size() > 0xFFFFU) {
        throw std::invalid_argument("secure message field too large");
    }
    Bytes wire;
    wire.reserve(16 + message.dataObject.size() + message.mac.size());
    wire.insert(wire.end(), kSecureMagic, kSecureMagic + 4);
    appendBe64(wire, message.ssc);
    appendBe16(wire, static_cast<std::uint16_t>(message.dataObject.size()));
    appendBe16(wire, static_cast<std::uint16_t>(message.mac.size()));
    wire.insert(wire.end(), message.dataObject.begin(), message.dataObject.end());
    wire.insert(wire.end(), message.mac.begin(), message.mac.end());
    return wire;
}

Result<SecureMessage> decodeSecureMessage(const Bytes& wire) {
    const std::size_t headerSize = 16;  // magic(4)+ssc(8)+dataLen(2)+macLen(2)
    if (wire.size() < headerSize) {
        return Result<SecureMessage>::reject(Status::MalformedPayload);
    }
    if (std::memcmp(wire.data(), kSecureMagic, sizeof(kSecureMagic)) != 0) {
        return Result<SecureMessage>::reject(Status::MalformedPayload);
    }

    SecureMessage message;
    message.ssc = getBe64(wire.data() + 4);
    std::uint16_t dataLength = getBe16(wire.data() + 12);
    std::uint16_t macLength = getBe16(wire.data() + 14);

    std::size_t position = headerSize;
    if (macLength != kCmacTagSize) {
        return Result<SecureMessage>::reject(Status::MalformedPayload);
    }
    if (dataLength < kAes128BlockSize ||
        (dataLength - kAes128BlockSize) % kAes128BlockSize != 0) {
        return Result<SecureMessage>::reject(Status::MalformedPayload);
    }
    if (position + dataLength + macLength != wire.size()) {
        return Result<SecureMessage>::reject(Status::MalformedPayload);
    }

    message.dataObject = sliceBytes(wire, position, dataLength);
    position += dataLength;
    message.mac = sliceBytes(wire, position, macLength);
    return Result<SecureMessage>::ok(std::move(message));
}

SecureChannel::SecureChannel(Bytes ksEnc, Bytes ksMac, std::uint64_t initialSsc)
    : ksEnc_(std::move(ksEnc)),
      ksMac_(std::move(ksMac)),
      encAes_(ksEnc_),
      macAes_(ksMac_),
      txSsc_(initialSsc) {}

Result<SecureMessage> SecureChannel::seal(const ApduHeader& header, const Bytes& plaintext) {
    if (txSsc_ == std::numeric_limits<std::uint64_t>::max()) {
        return Result<SecureMessage>::reject(Status::InvalidArgument);
    }

    Bytes padded = iso7816Pad(plaintext);
    Bytes iv = randomBytes(kAes128BlockSize);
    Bytes ciphertext = aesCbcEncryptBlocks(encAes_, iv.data(), padded);

    SecureMessage message;
    message.ssc = txSsc_++;
    message.dataObject = concatBytes({iv, ciphertext});

    Bytes macInput = concatBytes({be64Bytes(message.ssc), header.encode(), message.dataObject});
    message.mac = aesCmac(macAes_, macInput);
    return Result<SecureMessage>::ok(std::move(message));
}

Result<Bytes> SecureChannel::open(const ApduHeader& header, const SecureMessage& message) {
    // 1) SSC 单调检查：回退与重放旧报文在此阻断。
    if (hasRx_ && message.ssc <= lastRxSsc_) {
        Status status = (message.ssc == lastRxSsc_) ? Status::ReplayDetected
                                                    : Status::SscRollback;
        return Result<Bytes>::reject(status);
    }

    // 2) 结构与长度检查。
    if (message.mac.size() != kCmacTagSize) {
        return Result<Bytes>::reject(Status::MacInvalid);
    }
    if (message.dataObject.size() < 2 * kAes128BlockSize ||
        (message.dataObject.size() - kAes128BlockSize) % kAes128BlockSize != 0) {
        return Result<Bytes>::reject(Status::PaddingInvalid);
    }

    // 3) 先核验 CMAC（encrypt-then-MAC），常量时间比较。
    Bytes macInput = concatBytes({be64Bytes(message.ssc), header.encode(), message.dataObject});
    Bytes expectedMac = aesCmac(macAes_, macInput);
    if (!constantTimeEqual(expectedMac, message.mac)) {
        return Result<Bytes>::reject(Status::MacInvalid);
    }

    // 4) 解密并校验 ISO/IEC 7816-4 填充；填充错误与解密失败在宿主边界
    //    被映射为同一个 SecureRejected，不向调用方泄露预言机信息。
    const std::uint8_t* iv = message.dataObject.data();
    Bytes ciphertext(message.dataObject.begin() + kAes128BlockSize,
                     message.dataObject.end());
    Bytes padded = aesCbcDecryptBlocks(encAes_, iv, ciphertext);
    Bytes plaintext;
    if (!iso7816Unpad(padded, plaintext)) {
        return Result<Bytes>::reject(Status::PaddingInvalid);
    }

    hasRx_ = true;
    lastRxSsc_ = message.ssc;
    return Result<Bytes>::ok(std::move(plaintext));
}

Result<Bytes> SecureChannel::openWire(const ApduHeader& header, const Bytes& wire) {
    Result<SecureMessage> decoded = decodeSecureMessage(wire);
    if (!decoded.ok()) {
        return Result<Bytes>::reject(decoded.status());
    }
    return open(header, decoded.value());
}

}  // namespace seos
