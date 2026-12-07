#include "seos/handshake.hpp"

#include "seos/aes.hpp"

#include <cstring>
#include <stdexcept>

namespace seos {

namespace {

constexpr std::uint8_t kMagic[4] = {0x53, 0x45, 0x4F, 0x53};  // "SEOS"
constexpr std::uint8_t kVersion = 1;
constexpr std::size_t kFixedFieldCount = 6;

Bytes labelBytes(const char* label) {
    std::size_t length = std::strlen(label);
    return Bytes(reinterpret_cast<const std::uint8_t*>(label),
                 reinterpret_cast<const std::uint8_t*>(label) + length);
}

void appendFixedField(Bytes& out, const Bytes& field) {
    if (field.size() != kNonceSize) {
        throw std::invalid_argument("auth payload fixed fields must be exactly 16 bytes");
    }
    out.insert(out.end(), field.begin(), field.end());
}

// 进入双向响应标签的规范转录：域标签 + OID 长度前缀 + OID + 四个随机/贡献。
Bytes buildTranscript(const Bytes& oid, const AuthPayload& payload) {
    Bytes transcript = labelBytes("HID-SEOS-MUTUAL-AUTH-TRANSCRIPT-V1");
    appendBe16(transcript, static_cast<std::uint16_t>(oid.size()));
    transcript.insert(transcript.end(), oid.begin(), oid.end());
    transcript.insert(transcript.end(), payload.rndIcc.begin(), payload.rndIcc.end());
    transcript.insert(transcript.end(), payload.rndIfd.begin(), payload.rndIfd.end());
    transcript.insert(transcript.end(), payload.kIcc.begin(), payload.kIcc.end());
    transcript.insert(transcript.end(), payload.kIfd.begin(), payload.kIfd.end());
    return transcript;
}

Bytes shiftedResponseTag(const Aes128& macAes, std::uint8_t domain,
                        const Bytes& transcript, unsigned rotationBits) {
    Bytes tagInput = Bytes(1, domain);
    tagInput.insert(tagInput.end(), transcript.begin(), transcript.end());
    Bytes rawTag = aesCmac(macAes, tagInput);
    return rotateLeft128(rawTag, rotationBits);
}

}  // namespace

Bytes rotateLeft128(const Bytes& block, unsigned bits) {
    if (block.size() != kAes128BlockSize) {
        throw std::invalid_argument("rotateLeft128 expects a 16-byte block");
    }
    const unsigned shift = bits % 128U;
    Bytes result(kAes128BlockSize, 0);
    for (unsigned bit = 0; bit < 128; ++bit) {
        // 大端位序：结果第 bit 位 = 输入第 (bit + shift) mod 128 位。
        unsigned sourceBit = (bit + shift) % 128U;
        std::uint8_t source =
            static_cast<std::uint8_t>((block[sourceBit / 8] >> (7 - sourceBit % 8)) & 1U);
        if (source != 0) {
            result[bit / 8] |= static_cast<std::uint8_t>(1U << (7 - bit % 8));
        }
    }
    return result;
}

Bytes encodeAuthPayload(const AuthPayload& payload) {
    if (payload.oid.empty() || payload.oid.size() > kAdfOidMaxSize) {
        throw std::invalid_argument("ADF OID must be 1..64 bytes");
    }
    Bytes wire;
    wire.reserve(7 + payload.oid.size() + kFixedFieldCount * kNonceSize);
    wire.insert(wire.end(), kMagic, kMagic + 4);
    wire.push_back(kVersion);
    appendBe16(wire, static_cast<std::uint16_t>(payload.oid.size()));
    wire.insert(wire.end(), payload.oid.begin(), payload.oid.end());
    appendFixedField(wire, payload.rndIcc);
    appendFixedField(wire, payload.rndIfd);
    appendFixedField(wire, payload.kIcc);
    appendFixedField(wire, payload.kIfd);
    appendFixedField(wire, payload.respIcc);
    appendFixedField(wire, payload.respIfd);
    return wire;
}

Result<AuthPayload> decodeAuthPayload(const Bytes& wire) {
    const std::size_t headerSize = 7;  // magic(4) + version(1) + oidLen(2)
    if (wire.size() < headerSize) {
        return Result<AuthPayload>::reject(Status::MalformedPayload);
    }
    if (std::memcmp(wire.data(), kMagic, sizeof(kMagic)) != 0 || wire[4] != kVersion) {
        return Result<AuthPayload>::reject(Status::MalformedPayload);
    }
    std::uint16_t oidLength = getBe16(wire.data() + 5);
    std::size_t position = headerSize;
    if (oidLength == 0 || oidLength > kAdfOidMaxSize) {
        return Result<AuthPayload>::reject(Status::MalformedPayload);
    }
    if (position + oidLength > wire.size()) {
        return Result<AuthPayload>::reject(Status::MalformedPayload);
    }

    AuthPayload payload;
    payload.oid = sliceBytes(wire, position, oidLength);
    position += oidLength;

    const std::size_t fixedBytes = kFixedFieldCount * kNonceSize;
    if (wire.size() != position + fixedBytes) {
        return Result<AuthPayload>::reject(Status::MalformedPayload);
    }

    auto readField = [&](Bytes& field) {
        field = sliceBytes(wire, position, kNonceSize);
        position += kNonceSize;
    };
    readField(payload.rndIcc);
    readField(payload.rndIfd);
    readField(payload.kIcc);
    readField(payload.kIfd);
    readField(payload.respIcc);
    readField(payload.respIfd);
    return Result<AuthPayload>::ok(std::move(payload));
}

AuthPayload buildAuthPayload(const CardKeys& keys,
                            const Bytes& adfOid,
                            const Bytes& rndIfd,
                            const Bytes& kIfd,
                            const Bytes& rndIcc,
                            const Bytes& kIcc) {
    if (adfOid.empty() || adfOid.size() > kAdfOidMaxSize) {
        throw std::invalid_argument("ADF OID must be 1..64 bytes");
    }
    for (const Bytes* field : {&rndIfd, &kIfd, &rndIcc, &kIcc}) {
        if (field->size() != kNonceSize) {
            throw std::invalid_argument("challenge contributions must be exactly 16 bytes");
        }
    }

    AuthPayload payload;
    payload.oid = adfOid;
    payload.rndIcc = rndIcc;
    payload.rndIfd = rndIfd;
    payload.kIcc = kIcc;
    payload.kIfd = kIfd;

    const Aes128 macAes(keys.kMac);
    const Bytes transcript = buildTranscript(adfOid, payload);
    payload.respIcc = shiftedResponseTag(macAes, 0x11, transcript, kRotationIccBits);
    payload.respIfd = shiftedResponseTag(macAes, 0x22, transcript, kRotationIfdBits);
    return payload;
}

SessionKeys deriveSessionKeys(const CardKeys& authKeys, const AuthPayload& payload) {
    const Bytes material =
        concatBytes({payload.rndIcc, payload.rndIfd, payload.kIcc, payload.kIfd});

    const Aes128 encAes(authKeys.kEnc);
    const Aes128 macAes(authKeys.kMac);

    SessionKeys session;
    session.ksEnc = aesCmac(encAes, concatBytes({labelBytes("HID-SEOS-KS-ENC-V1"), material}));
    session.ksMac = aesCmac(macAes, concatBytes({labelBytes("HID-SEOS-KS-MAC-V1"), material}));

    Bytes sscBlock =
        aesCmac(macAes, concatBytes({labelBytes("HID-SEOS-SSC-V1"), material}));
    session.sscInitial = getBe64(sscBlock.data());
    return session;
}

Result<SessionKeys> verifyAuthPayload(const CardKeys& authKeys,
                                     const Bytes& expectedOid,
                                     const AuthPayload& payload) {
    if (expectedOid.empty() || expectedOid.size() > kAdfOidMaxSize) {
        return Result<SessionKeys>::reject(Status::InvalidArgument);
    }
    for (const Bytes* field : {&payload.oid, &payload.rndIcc, &payload.rndIfd,
                              &payload.kIcc, &payload.kIfd, &payload.respIcc,
                              &payload.respIfd}) {
        if (field->empty() || (field != &payload.oid && field->size() != kNonceSize)) {
            return Result<SessionKeys>::reject(Status::MalformedPayload);
        }
    }

    // 1) ADF OID 绑定：载荷声明的 OID 必须与当前密钥上下文一致，
    //    且 OID 已进入响应转录，跨 ADF 串用密钥无法通过后续校验。
    if (payload.oid != expectedOid) {
        return Result<SessionKeys>::reject(Status::CrossAdfRejected);
    }

    // 2) 阻断 Rnd.IFD 被原样反射为 Rnd.ICC（反射/中继攻击特征）。
    if (constantTimeEqual(payload.rndIcc, payload.rndIfd)) {
        return Result<SessionKeys>::reject(Status::ReflectionRejected);
    }

    // 3) 常量时间校验两个循环移位后的双向响应。
    const Aes128 macAes(authKeys.kMac);
    const Bytes transcript = buildTranscript(expectedOid, payload);
    const Bytes expectedRespIcc =
        shiftedResponseTag(macAes, 0x11, transcript, kRotationIccBits);
    const Bytes expectedRespIfd =
        shiftedResponseTag(macAes, 0x22, transcript, kRotationIfdBits);

    if (!constantTimeEqual(payload.respIcc, expectedRespIcc) ||
        !constantTimeEqual(payload.respIfd, expectedRespIfd)) {
        return Result<SessionKeys>::reject(Status::AuthenticationFailed);
    }

    // 4) 派生会话密钥与初始 SSC。
    return Result<SessionKeys>::ok(deriveSessionKeys(authKeys, payload));
}

Result<SessionKeys> verifyAuthWire(const Bytes& masterKey,
                                  const Bytes& adfOid,
                                  const Bytes& diversifier,
                                  const Bytes& payloadWire) {
    Result<AuthPayload> decoded = decodeAuthPayload(payloadWire);
    if (!decoded.ok()) {
        return Result<SessionKeys>::reject(decoded.status());
    }
    CardKeys authKeys = deriveCardKeys(masterKey, adfOid, diversifier);
    return verifyAuthPayload(authKeys, adfOid, decoded.value());
}

}  // namespace seos
