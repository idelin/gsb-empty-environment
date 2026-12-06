#include "hdcp23/messages.hpp"

#include <limits>

namespace hdcp23 {

ReceiverId receiver_id_from_u64(std::uint64_t value) {
    ReceiverId id{};
    for (std::size_t i = 0; i < kReceiverIdLength; ++i) {
        id[i] = static_cast<std::uint8_t>((value >> (32 - 8 * i)) & 0xffU);
    }
    return id;
}

std::uint64_t receiver_id_to_u64(const ReceiverId& id) {
    std::uint64_t value = 0;
    for (std::uint8_t byte : id) {
        value = (value << 8) | byte;
    }
    return value;
}

Random64 random64_from_u64(std::uint64_t value) {
    Random64 bytes{};
    store_be_u64(bytes.data(), value);
    return bytes;
}

std::uint64_t random64_to_u64(const Random64& value) {
    return load_be_u64(value.data());
}

ByteVector DeviceCertificate::encode() const {
    if (tbs.size() > std::numeric_limits<std::uint16_t>::max() ||
        signature.size() > std::numeric_limits<std::uint16_t>::max()) {
        throw ProtocolError("device certificate field exceeds uint16 length");
    }
    ByteWriter writer;
    writer.write_u16_be(static_cast<std::uint16_t>(tbs.size()));
    writer.write_bytes(tbs);
    writer.write_u16_be(static_cast<std::uint16_t>(signature.size()));
    writer.write_bytes(signature);
    return writer.take();
}

DeviceCertificate DeviceCertificate::decode(const ByteVector& bytes) {
    ByteReader reader(bytes);
    DeviceCertificate certificate;
    const std::uint16_t tbs_length = reader.read_u16_be();
    certificate.tbs = reader.read_bytes(tbs_length);
    const std::uint16_t signature_length = reader.read_u16_be();
    certificate.signature = reader.read_bytes(signature_length);
    if (!reader.eof()) {
        throw ProtocolError("trailing bytes after device certificate");
    }
    return certificate;
}

ByteVector AkeInit::encode() const {
    ByteWriter writer;
    writer.write_u64_be(r_tx);
    writer.write_fixed(tx_caps);
    return writer.take();
}

AkeInit AkeInit::decode(const ByteVector& bytes) {
    ByteReader reader(bytes);
    AkeInit message;
    message.r_tx = reader.read_u64_be();
    message.tx_caps = reader.read_fixed<kCapsLength>();
    if (!reader.eof()) {
        throw ProtocolError("trailing bytes after AKE_Init");
    }
    return message;
}

ByteVector AkeSendCert::encode() const {
    const ByteVector certificate_bytes = certificate.encode();
    if (certificate_bytes.size() > std::numeric_limits<std::uint16_t>::max()) {
        throw ProtocolError("encoded device certificate exceeds uint16 length");
    }
    ByteWriter writer;
    writer.write_fixed(receiver_id);
    writer.write_u16_be(static_cast<std::uint16_t>(certificate_bytes.size()));
    writer.write_bytes(certificate_bytes);
    writer.write_u64_be(r_rx);
    writer.write_fixed(rx_caps);
    return writer.take();
}

AkeSendCert AkeSendCert::decode(const ByteVector& bytes) {
    ByteReader reader(bytes);
    AkeSendCert message;
    message.receiver_id = reader.read_fixed<kReceiverIdLength>();
    const std::uint16_t certificate_length = reader.read_u16_be();
    const ByteVector certificate_bytes = reader.read_bytes(certificate_length);
    message.certificate = DeviceCertificate::decode(certificate_bytes);
    message.r_rx = reader.read_u64_be();
    message.rx_caps = reader.read_fixed<kCapsLength>();
    if (!reader.eof()) {
        throw ProtocolError("trailing bytes after AKE_Send_Cert");
    }
    return message;
}

ByteVector AkeNoStoredKm::encode() const {
    if (encrypted_km.size() > std::numeric_limits<std::uint32_t>::max()) {
        throw ProtocolError("encrypted km is too large");
    }
    ByteWriter writer;
    writer.write_u32_be(static_cast<std::uint32_t>(encrypted_km.size()));
    writer.write_bytes(encrypted_km);
    return writer.take();
}

AkeNoStoredKm AkeNoStoredKm::decode(const ByteVector& bytes) {
    ByteReader reader(bytes);
    AkeNoStoredKm message;
    const std::uint32_t length = reader.read_u32_be();
    message.encrypted_km = reader.read_bytes(length);
    if (!reader.eof()) {
        throw ProtocolError("trailing bytes after AKE_No_Stored_km");
    }
    return message;
}

ByteVector AkeStoredKm::encode() const {
    ByteWriter writer;
    writer.write_fixed(e_kh_km);
    writer.write_fixed(m);
    return writer.take();
}

AkeStoredKm AkeStoredKm::decode(const ByteVector& bytes) {
    ByteReader reader(bytes);
    AkeStoredKm message;
    message.e_kh_km = reader.read_fixed<kMasterKeyLength>();
    message.m = reader.read_fixed<kMasterKeyLength>();
    if (!reader.eof()) {
        throw ProtocolError("trailing bytes after AKE_Stored_km");
    }
    return message;
}

ByteVector AkeSendHPrime::encode() const {
    ByteWriter writer;
    writer.write_fixed(h_prime);
    return writer.take();
}

AkeSendHPrime AkeSendHPrime::decode(const ByteVector& bytes) {
    ByteReader reader(bytes);
    AkeSendHPrime message;
    message.h_prime = reader.read_fixed<kHPrimeLength>();
    if (!reader.eof()) {
        throw ProtocolError("trailing bytes after AKE_Send_H_prime");
    }
    return message;
}

ByteVector LcInit::encode() const {
    ByteWriter writer;
    writer.write_u64_be(r_n);
    return writer.take();
}

LcInit LcInit::decode(const ByteVector& bytes) {
    ByteReader reader(bytes);
    LcInit message;
    message.r_n = reader.read_u64_be();
    if (!reader.eof()) {
        throw ProtocolError("trailing bytes after LC_Init");
    }
    return message;
}

ByteVector LcSendLPrime::encode() const {
    ByteWriter writer;
    writer.write_fixed(l_prime);
    return writer.take();
}

LcSendLPrime LcSendLPrime::decode(const ByteVector& bytes) {
    ByteReader reader(bytes);
    LcSendLPrime message;
    message.l_prime = reader.read_fixed<kLPrimeLength>();
    if (!reader.eof()) {
        throw ProtocolError("trailing bytes after LC_Send_L_prime");
    }
    return message;
}

ByteVector SkeSendEks::encode() const {
    ByteWriter writer;
    writer.write_fixed(e_ks);
    writer.write_u64_be(r_iv);
    return writer.take();
}

SkeSendEks SkeSendEks::decode(const ByteVector& bytes) {
    ByteReader reader(bytes);
    SkeSendEks message;
    message.e_ks = reader.read_fixed<kSessionKeyLength>();
    message.r_iv = reader.read_u64_be();
    if (!reader.eof()) {
        throw ProtocolError("trailing bytes after SKE_Send_Eks");
    }
    return message;
}

}  // namespace hdcp23
