#include "dmrpsync/pi_header.hpp"

#include "dmrpsync/crc16.hpp"

#include <cstdio>

namespace dmrpsync {

namespace {

std::string hexByte(uint8_t value) {
    char buffer[8];
    std::snprintf(buffer, sizeof(buffer), "0x%02X",
                  static_cast<unsigned>(value));
    return std::string(buffer);
}

} // namespace

Bytes PiHeader::serialize() const {
    Bytes wire(WIRE_SIZE, 0);
    wire[0] = MAGIC0;
    wire[1] = MAGIC1;
    wire[2] = version;
    wire[3] = algorithmId;
    storeBe16(wire.data() + 4, keyId);
    storeBe32(wire.data() + 6, mi);
    const uint16_t checksum = Crc16Ccitt::compute(wire.data(), WIRE_SIZE - 2);
    storeBe16(wire.data() + 10, checksum);
    return wire;
}

Status PiHeader::parse(const uint8_t* data, size_t length, PiHeader& out) {
    if (data == nullptr || length != WIRE_SIZE) {
        return Status::failure(Error::MalformedLength,
                               "PI header must be exactly 12 octets");
    }
    if (data[0] != MAGIC0 || data[1] != MAGIC1) {
        return Status::failure(Error::BadMagic, "PI magic mismatch");
    }
    if (data[2] != WIRE_VERSION) {
        return Status::failure(Error::BadVersion, "Unsupported PI header version");
    }

    const uint16_t expectedCrc = loadBe16(data + 10);
    const uint16_t actualCrc = Crc16Ccitt::compute(data, WIRE_SIZE - 2);
    if (expectedCrc != actualCrc) {
        return Status::failure(Error::BadCrc, "PI header CRC-16 mismatch");
    }

    out.version = data[2];
    out.algorithmId = data[3];
    out.keyId = loadBe16(data + 4);
    out.mi = loadBe32(data + 6);
    out.crc = expectedCrc;
    return Status::success();
}

Status PiHeader::validate(const KeyRegistry& registry,
                          uint8_t requiredAlgorithm) const {
    if (algorithmId != requiredAlgorithm) {
        return Status::failure(
            Error::UnsupportedAlgorithm,
            "Algorithm ID " + hexByte(algorithmId) +
                " rejected: only AES-256 (0x25) is permitted");
    }
    if (!registry.has(keyId)) {
        return Status::failure(Error::UnknownKeyId,
                               "Key ID " + std::to_string(keyId) +
                                   " is not registered");
    }
    return Status::success();
}

} // namespace dmrpsync
