#include "bissca/biss_messages.hpp"

#include "bissca/hmac.hpp"

#include <algorithm>
#include <cstring>

namespace bissca {

namespace {

Bytes domainBytes(const char* text) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(text);
    size_t len = std::strlen(text);
    return Bytes(p, p + len);
}

} // namespace

MessageHeader parseMessageHeader(const Bytes& message, uint8_t expectedType) {
    if (message.size() < 12) {
        throwError(ErrorCode::MessageTooShort, "BISS-CA message shorter than 12-byte envelope");
    }
    MessageHeader h;
    h.magic = readU16Be(message.data() + 0);
    h.version = message[2];
    h.type = message[3];
    h.seq = readU32Be(message.data() + 4);
    h.bodyLength = readU16Be(message.data() + 8);
    h.flags = message[10];
    h.reserved = message[11];

    if (h.magic != BISS_CA_MAGIC) {
        throwError(ErrorCode::BadMagic, "expected BISS-CA magic 0x4243");
    }
    if (h.version != BISS_CA_VERSION) {
        throwError(ErrorCode::BadVersion, "unsupported BISS-CA protocol version");
    }
    if (expectedType != 0 && h.type != expectedType) {
        throwError(ErrorCode::BadMessageType, "message type does not match expected EMM/ECM");
    }
    if (message.size() != 12u + h.bodyLength) {
        throwError(ErrorCode::LengthMismatch,
                   "envelope bodyLength does not match message size");
    }
    return h;
}

Bytes buildEnvelope(uint8_t type, uint32_t seq, uint8_t flags, const Bytes& body) {
    if (body.size() > 0xFFFF) throwError(ErrorCode::InvalidArgument, "body too large");
    ByteWriter writer(12 + body.size());
    writer.u16(BISS_CA_MAGIC);
    writer.u8(BISS_CA_VERSION);
    writer.u8(type);
    writer.u32(seq);
    writer.u16(static_cast<uint16_t>(body.size()));
    writer.u8(flags);
    writer.u8(0);
    writer.bytes(body);
    return writer.take();
}

Bytes buildEmm(const RsaPublicKey& receiverPublicKey, const ReceiverIdentity& receiver,
               uint32_t emmSeq, const Bytes& revocationBitmap,
               const Bytes& esw, Rng& rng, uint8_t flags) {
    if (esw.size() != ESW_LEN) {
        throwError(ErrorCode::InvalidArgument, "ESW must be 16 bytes");
    }
    if (revocationBitmap.size() > 0xFFFF) {
        throwError(ErrorCode::InvalidArgument, "revocation bitmap too large");
    }
    Bytes oaep = rsaOaepEncrypt(receiverPublicKey, esw, rng);
    if (oaep.size() != RSA2048_CIPHERTEXT_LEN) {
        throwError(ErrorCode::CryptoError, "RSA-OAEP ciphertext must be 256 bytes");
    }

    Bytes digest = receiver.digest();
    ByteWriter body;
    body.bytes(digest);
    body.u16(static_cast<uint16_t>(revocationBitmap.size()));
    body.bytes(revocationBitmap);
    body.bytes(oaep);
    return buildEnvelope(MSG_TYPE_EMM, emmSeq, flags, body.take());
}

ParsedEmm parseEmm(const Bytes& message) {
    ParsedEmm out;
    out.header = parseMessageHeader(message, MSG_TYPE_EMM);
    out.seq = out.header.seq;
    ByteReader reader(message.data() + 12, out.header.bodyLength);
    out.targetDigest = reader.takeBytes(RECEIVER_DIGEST_LEN);
    uint16_t bitmapLen = reader.u16();
    out.revocationBitmap = reader.takeBytes(bitmapLen);
    out.oaepCiphertext = reader.takeBytes(RSA2048_CIPHERTEXT_LEN);
    if (reader.remaining() != 0) {
        throwError(ErrorCode::LengthMismatch, "trailing bytes in EMM body");
    }
    return out;
}

EcmKeys deriveEcmKeys(const Bytes& esw) {
    if (esw.size() != ESW_LEN) {
        throwError(ErrorCode::InvalidArgument, "ESW must be 16 bytes");
    }
    EcmKeys keys;
    Bytes aesMac = hmacSha256(esw, domainBytes("BISSCA-ECM-AES128-KEY/v1"));
    keys.aesKey.assign(aesMac.begin(), aesMac.begin() + CW_LEN);
    keys.macKey = hmacSha256(esw, domainBytes("BISSCA-ECM-HMAC256-KEY/v1"));
    if (keys.macKey.size() != ECM_MAC_LEN) {
        throwError(ErrorCode::CryptoError, "derived MAC key length invalid");
    }
    return keys;
}

Bytes buildEcm(const Bytes& esw, const EcmPlaintext& ecm, Rng& rng,
               uint32_t ecmSeq, uint8_t flags) {
    if (ecm.pid > 0x1FFF) throwError(ErrorCode::InvalidArgument, "ECM PID exceeds 13 bits");
    if (ecm.cwEven.size() != CW_LEN || ecm.cwOdd.size() != CW_LEN) {
        throwError(ErrorCode::InvalidArgument, "CWs must be 16 bytes");
    }
    EcmKeys keys = deriveEcmKeys(esw);

    Bytes ivEven = rng.bytes(ECM_IV_LEN);
    Bytes ivOdd = rng.bytes(ECM_IV_LEN);
    Bytes cwEvenEnc = aes128CbcEncrypt(keys.aesKey, ivEven, ecm.cwEven);
    Bytes cwOddEnc = aes128CbcEncrypt(keys.aesKey, ivOdd, ecm.cwOdd);
    if (cwEvenEnc.size() != ECM_CW_ENVELOPE_LEN || cwOddEnc.size() != ECM_CW_ENVELOPE_LEN) {
        throwError(ErrorCode::CryptoError, "CW envelope length unexpected");
    }

    ByteWriter fields;
    fields.u32(ecm.cp);
    fields.u16(ecm.pid);
    fields.u8(0x01); // flags: CW pair present
    fields.u8(0x00); // reserved
    fields.bytes(ivEven);
    fields.bytes(cwEvenEnc);
    fields.bytes(ivOdd);
    fields.bytes(cwOddEnc);
    Bytes bodyFields = fields.take();

    const uint16_t bodyLength = static_cast<uint16_t>(bodyFields.size() + ECM_MAC_LEN);
    ByteWriter header;
    header.u16(BISS_CA_MAGIC);
    header.u8(BISS_CA_VERSION);
    header.u8(MSG_TYPE_ECM);
    header.u32(ecmSeq);
    header.u16(bodyLength);
    header.u8(flags);
    header.u8(0);
    Bytes prefix = header.take();
    prefix.insert(prefix.end(), bodyFields.begin(), bodyFields.end());

    Bytes mac = hmacSha256(keys.macKey, prefix);
    Bytes message = std::move(prefix);
    message.insert(message.end(), mac.begin(), mac.end());
    return message;
}

ParsedEcm parseEcm(const Bytes& message) {
    ParsedEcm out;
    out.header = parseMessageHeader(message, MSG_TYPE_ECM);
    const uint16_t expectedBodyLength =
        4 + 2 + 1 + 1 +
        ECM_IV_LEN * 2 +          // ivEven + ivOdd
        ECM_CW_ENVELOPE_LEN * 2 + // cwEvenEnc + cwOddEnc
        ECM_MAC_LEN;
    if (out.header.bodyLength != expectedBodyLength) {
        throwError(ErrorCode::EcmMalformed, "ECM body length does not match fixed layout");
    }
    ByteReader reader(message.data() + 12, out.header.bodyLength);
    out.cp = reader.u32();
    out.pid = reader.u16();
    out.flags = reader.u8();
    uint8_t reserved = reader.u8();
    (void)reserved;
    out.ivEven = reader.takeBytes(ECM_IV_LEN);
    out.cwEvenEnc = reader.takeBytes(ECM_CW_ENVELOPE_LEN);
    out.ivOdd = reader.takeBytes(ECM_IV_LEN);
    out.cwOddEnc = reader.takeBytes(ECM_CW_ENVELOPE_LEN);
    out.mac = reader.takeBytes(ECM_MAC_LEN);
    if (reader.remaining() != 0) {
        throwError(ErrorCode::EcmMalformed, "trailing bytes in ECM body");
    }
    return out;
}

bool verifyEcmMac(const Bytes& message, const ParsedEcm& ecm, const EcmKeys& keys) {
    if (message.size() < ECM_MAC_LEN) return false;
    Bytes prefix(message.begin(), message.end() - static_cast<ptrdiff_t>(ECM_MAC_LEN));
    Bytes expected = hmacSha256(keys.macKey, prefix);
    return constantTimeEqual(expected, ecm.mac);
}

DecryptedCws decryptEcmCws(const ParsedEcm& ecm, const EcmKeys& keys) {
    DecryptedCws out;
    try {
        out.cwEven = aes128CbcDecrypt(keys.aesKey, ecm.ivEven, ecm.cwEvenEnc);
        out.cwOdd = aes128CbcDecrypt(keys.aesKey, ecm.ivOdd, ecm.cwOddEnc);
    } catch (const BissCaError&) {
        throwError(ErrorCode::EcmDecryptFailed, "AES-CBC CW unwrap failed");
    }
    if (out.cwEven.size() != CW_LEN || out.cwOdd.size() != CW_LEN) {
        throwError(ErrorCode::EcmDecryptFailed, "decrypted CW length invalid");
    }
    return out;
}

} // namespace bissca
