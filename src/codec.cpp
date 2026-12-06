#include "felica/frames.hpp"

#include <algorithm>
#include <limits>

namespace felica {
namespace {

void appendU16(std::vector<Byte>& out, std::uint16_t value) {
    out.push_back(static_cast<Byte>(value >> 8));
    out.push_back(static_cast<Byte>(value & 0xFFU));
}

void appendU24(std::vector<Byte>& out, std::uint32_t value) {
    out.push_back(static_cast<Byte>((value >> 16) & 0xFFU));
    out.push_back(static_cast<Byte>((value >> 8) & 0xFFU));
    out.push_back(static_cast<Byte>(value & 0xFFU));
}

bool readU16(const std::vector<Byte>& bytes, std::size_t& offset, std::uint16_t& out) {
    if (offset + 2 > bytes.size()) {
        return false;
    }
    out = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(bytes[offset]) << 8) |
        static_cast<std::uint16_t>(bytes[offset + 1]));
    offset += 2;
    return true;
}

bool readU24(const std::vector<Byte>& bytes, std::size_t& offset, std::uint32_t& out) {
    if (offset + 3 > bytes.size()) {
        return false;
    }
    out = (static_cast<std::uint32_t>(bytes[offset]) << 16) |
          (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
          static_cast<std::uint32_t>(bytes[offset + 2]);
    offset += 3;
    return true;
}

bool validWcnt(std::uint32_t value) {
    return value <= kWcntMask;
}

bool readByte(const std::vector<Byte>& bytes, std::size_t& offset, Byte& out) {
    if (offset >= bytes.size()) {
        return false;
    }
    out = bytes[offset++];
    return true;
}

bool readBlock(const std::vector<Byte>& bytes, std::size_t& offset, Block& out) {
    if (offset + kBlockSize > bytes.size()) {
        return false;
    }
    std::copy(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
              bytes.begin() + static_cast<std::ptrdiff_t>(offset + kBlockSize),
              out.begin());
    offset += kBlockSize;
    return true;
}

bool readMac(const std::vector<Byte>& bytes, std::size_t& offset, Mac& out) {
    if (offset + kMacSize > bytes.size()) {
        return false;
    }
    std::copy(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
              bytes.begin() + static_cast<std::ptrdiff_t>(offset + kMacSize),
              out.begin());
    offset += kMacSize;
    return true;
}

void appendBlock(std::vector<Byte>& out, const Block& block) {
    out.insert(out.end(), block.begin(), block.end());
}

void appendMac(std::vector<Byte>& out, const Mac& mac) {
    out.insert(out.end(), mac.begin(), mac.end());
}

bool exactSize(const std::vector<Byte>& bytes, std::size_t expected) {
    return bytes.size() == expected;
}

bool readBlockList(const std::vector<Byte>& bytes,
                   std::size_t& offset,
                   Byte count,
                   std::vector<std::uint16_t>& out) {
    out.clear();
    out.reserve(count);
    for (Byte i = 0; i < count; ++i) {
        std::uint16_t block = 0;
        if (!readU16(bytes, offset, block)) {
            return false;
        }
        out.push_back(block);
    }
    return true;
}

}  // namespace

std::vector<Byte> PollingRequest::encode() const {
    std::vector<Byte> out;
    out.reserve(6);
    out.push_back(commands::Polling);
    appendU16(out, system_code);
    out.push_back(request_code);
    out.push_back(time_slot);
    return out;
}

bool PollingRequest::decode(const std::vector<Byte>& bytes, PollingRequest& out) {
    if (!exactSize(bytes, 5) || bytes[0] != commands::Polling) {
        return false;
    }
    PollingRequest parsed{};
    parsed.system_code = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(bytes[1]) << 8) | bytes[2]);
    parsed.request_code = bytes[3];
    parsed.time_slot = bytes[4];
    out = parsed;
    return true;
}

std::vector<Byte> PollingResponse::encode() const {
    std::vector<Byte> out;
    out.reserve(19);
    out.push_back(commands::PollingResponse);
    out.insert(out.end(), idm.begin(), idm.end());
    out.insert(out.end(), pmm.begin(), pmm.end());
    appendU16(out, request_data);
    return out;
}

bool PollingResponse::decode(const std::vector<Byte>& bytes, PollingResponse& out) {
    if (!exactSize(bytes, 19) || bytes[0] != commands::PollingResponse) {
        return false;
    }
    PollingResponse parsed{};
    std::copy(bytes.begin() + 1, bytes.begin() + 9, parsed.idm.begin());
    std::copy(bytes.begin() + 9, bytes.begin() + 17, parsed.pmm.begin());
    parsed.request_data = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(bytes[17]) << 8) | bytes[18]);
    out = parsed;
    return true;
}

std::vector<Byte> Authentication1::encode() const {
    if (node_codes.size() > 255 || service_codes.size() > 255) {
        return {};
    }

    std::vector<Byte> out;
    out.reserve(43 + node_codes.size() * 2 + service_codes.size() * 2);
    out.push_back(commands::Authentication1);
    out.insert(out.end(), idm.begin(), idm.end());
    out.push_back(static_cast<Byte>(node_codes.size()));
    out.push_back(static_cast<Byte>(service_codes.size()));
    for (std::uint16_t node : node_codes) {
        appendU16(out, node);
    }
    for (std::uint16_t service : service_codes) {
        appendU16(out, service);
    }
    out.insert(out.end(), m1c.begin(), m1c.end());
    out.insert(out.end(), m2c.begin(), m2c.end());
    return out;
}

bool Authentication1::decode(const std::vector<Byte>& bytes, Authentication1& out) {
    if (bytes.size() < 43 || bytes[0] != commands::Authentication1) {
        return false;
    }

    Authentication1 parsed{};
    std::copy(bytes.begin() + 1, bytes.begin() + 9, parsed.idm.begin());
    const Byte node_count = bytes[9];
    const Byte service_count = bytes[10];
    const std::size_t expected = 43 + static_cast<std::size_t>(node_count) * 2 +
                                 static_cast<std::size_t>(service_count) * 2;
    if (!exactSize(bytes, expected)) {
        return false;
    }

    std::size_t offset = 11;
    parsed.node_codes.reserve(node_count);
    for (Byte i = 0; i < node_count; ++i) {
        std::uint16_t node = 0;
        if (!readU16(bytes, offset, node)) {
            return false;
        }
        parsed.node_codes.push_back(node);
    }
    parsed.service_codes.reserve(service_count);
    for (Byte i = 0; i < service_count; ++i) {
        std::uint16_t service = 0;
        if (!readU16(bytes, offset, service)) {
            return false;
        }
        parsed.service_codes.push_back(service);
    }
    if (!readBlock(bytes, offset, parsed.m1c) ||
        !readBlock(bytes, offset, parsed.m2c) ||
        offset != bytes.size()) {
        return false;
    }
    out = parsed;
    return true;
}

std::vector<Byte> Authentication1Response::encode() const {
    std::vector<Byte> out;
    out.reserve(33);
    out.push_back(commands::Authentication1Response);
    appendBlock(out, m2r_encrypted);
    appendBlock(out, m3r_encrypted);
    return out;
}

bool Authentication1Response::decode(const std::vector<Byte>& bytes,
                                     Authentication1Response& out) {
    if (!exactSize(bytes, 33) || bytes[0] != commands::Authentication1Response) {
        return false;
    }
    Authentication1Response parsed{};
    std::copy(bytes.begin() + 1, bytes.begin() + 17, parsed.m2r_encrypted.begin());
    std::copy(bytes.begin() + 17, bytes.begin() + 33, parsed.m3r_encrypted.begin());
    out = parsed;
    return true;
}

std::vector<Byte> Authentication2::encode() const {
    std::vector<Byte> out;
    out.reserve(17);
    out.push_back(commands::Authentication2);
    appendBlock(out, m3c_encrypted);
    return out;
}

bool Authentication2::decode(const std::vector<Byte>& bytes, Authentication2& out) {
    if (!exactSize(bytes, 17) || bytes[0] != commands::Authentication2) {
        return false;
    }
    Authentication2 parsed{};
    std::copy(bytes.begin() + 1, bytes.begin() + 17, parsed.m3c_encrypted.begin());
    out = parsed;
    return true;
}

std::vector<Byte> Authentication2Response::encode() const {
    std::vector<Byte> out;
    out.reserve(18);
    out.push_back(commands::Authentication2Response);
    out.push_back(status);
    appendBlock(out, m4r);
    return out;
}

bool Authentication2Response::decode(const std::vector<Byte>& bytes,
                                     Authentication2Response& out) {
    if (!exactSize(bytes, 18) || bytes[0] != commands::Authentication2Response) {
        return false;
    }
    Authentication2Response parsed{};
    parsed.status = bytes[1];
    std::copy(bytes.begin() + 2, bytes.begin() + 18, parsed.m4r.begin());
    out = parsed;
    return true;
}

std::vector<Byte> ReadWithMAC::encode() const {
    if (block_numbers.size() > 255 || !validWcnt(wcnt)) {
        return {};
    }
    std::vector<Byte> out;
    out.reserve(23 + block_numbers.size() * 2);
    out.push_back(commands::ReadWithMAC);
    out.insert(out.end(), idm.begin(), idm.end());
    appendU16(out, service_code);
    out.push_back(static_cast<Byte>(block_numbers.size()));
    for (std::uint16_t block : block_numbers) {
        appendU16(out, block);
    }
    appendU24(out, wcnt);
    appendMac(out, mac);
    return out;
}

bool ReadWithMAC::decode(const std::vector<Byte>& bytes, ReadWithMAC& out) {
    if (bytes.size() < 23 || bytes[0] != commands::ReadWithMAC) {
        return false;
    }
    ReadWithMAC parsed{};
    std::copy(bytes.begin() + 1, bytes.begin() + 9, parsed.idm.begin());
    std::size_t offset = 9;
    if (!readU16(bytes, offset, parsed.service_code)) {
        return false;
    }
    Byte count = 0;
    if (!readByte(bytes, offset, count)) {
        return false;
    }
    const std::size_t expected = 23 + static_cast<std::size_t>(count) * 2;
    if (!exactSize(bytes, expected)) {
        return false;
    }
    if (!readBlockList(bytes, offset, count, parsed.block_numbers) ||
        !readU24(bytes, offset, parsed.wcnt) ||
        !readMac(bytes, offset, parsed.mac) ||
        offset != bytes.size() ||
        !validWcnt(parsed.wcnt)) {
        return false;
    }
    out = parsed;
    return true;
}

std::vector<Byte> ReadWithMACResponse::encode() const {
    if (block_numbers.size() > 255 || data.size() != block_numbers.size() ||
        !validWcnt(wcnt)) {
        return {};
    }
    std::vector<Byte> out;
    out.reserve(24 + block_numbers.size() * 2 + data.size() * kBlockSize);
    out.push_back(commands::ReadWithMACResponse);
    out.push_back(status);
    out.insert(out.end(), idm.begin(), idm.end());
    appendU16(out, service_code);
    out.push_back(static_cast<Byte>(block_numbers.size()));
    for (std::uint16_t block : block_numbers) {
        appendU16(out, block);
    }
    appendU24(out, wcnt);
    for (const Block& block : data) {
        appendBlock(out, block);
    }
    appendMac(out, mac);
    return out;
}

bool ReadWithMACResponse::decode(const std::vector<Byte>& bytes,
                                 ReadWithMACResponse& out) {
    if (bytes.size() < 24 || bytes[0] != commands::ReadWithMACResponse) {
        return false;
    }
    ReadWithMACResponse parsed{};
    parsed.status = bytes[1];
    std::copy(bytes.begin() + 2, bytes.begin() + 10, parsed.idm.begin());
    std::size_t offset = 10;
    if (!readU16(bytes, offset, parsed.service_code)) {
        return false;
    }
    Byte count = 0;
    if (!readByte(bytes, offset, count)) {
        return false;
    }
    const std::size_t expected = 24 + static_cast<std::size_t>(count) * 2 +
                                 static_cast<std::size_t>(count) * kBlockSize;
    if (!exactSize(bytes, expected)) {
        return false;
    }
    if (!readBlockList(bytes, offset, count, parsed.block_numbers) ||
        !readU24(bytes, offset, parsed.wcnt)) {
        return false;
    }
    parsed.data.resize(count);
    for (Byte i = 0; i < count; ++i) {
        if (!readBlock(bytes, offset, parsed.data[i])) {
            return false;
        }
    }
    if (!readMac(bytes, offset, parsed.mac) || offset != bytes.size() ||
        !validWcnt(parsed.wcnt)) {
        return false;
    }
    out = parsed;
    return true;
}

std::vector<Byte> WriteWithMAC::encode() const {
    if (!validWcnt(wcnt)) {
        return {};
    }
    std::vector<Byte> out;
    out.reserve(39);
    out.push_back(commands::WriteWithMAC);
    out.insert(out.end(), idm.begin(), idm.end());
    appendU16(out, service_code);
    appendU16(out, block_number);
    appendU24(out, wcnt);
    appendBlock(out, data);
    appendMac(out, mac);
    return out;
}

bool WriteWithMAC::decode(const std::vector<Byte>& bytes, WriteWithMAC& out) {
    if (!exactSize(bytes, 40) || bytes[0] != commands::WriteWithMAC) {
        return false;
    }
    WriteWithMAC parsed{};
    std::copy(bytes.begin() + 1, bytes.begin() + 9, parsed.idm.begin());
    std::size_t offset = 9;
    if (!readU16(bytes, offset, parsed.service_code) ||
        !readU16(bytes, offset, parsed.block_number) ||
        !readU24(bytes, offset, parsed.wcnt) ||
        !readBlock(bytes, offset, parsed.data) ||
        !readMac(bytes, offset, parsed.mac) ||
        offset != bytes.size() ||
        !validWcnt(parsed.wcnt)) {
        return false;
    }
    out = parsed;
    return true;
}

std::vector<Byte> WriteWithMACResponse::encode() const {
    if (!validWcnt(wcnt)) {
        return {};
    }
    std::vector<Byte> out;
    out.reserve(25);
    out.push_back(commands::WriteWithMACResponse);
    out.push_back(status);
    out.insert(out.end(), idm.begin(), idm.end());
    appendU16(out, service_code);
    appendU16(out, block_number);
    appendU24(out, wcnt);
    appendMac(out, mac);
    return out;
}

bool WriteWithMACResponse::decode(const std::vector<Byte>& bytes,
                                  WriteWithMACResponse& out) {
    if (!exactSize(bytes, 25) || bytes[0] != commands::WriteWithMACResponse) {
        return false;
    }
    WriteWithMACResponse parsed{};
    parsed.status = bytes[1];
    std::copy(bytes.begin() + 2, bytes.begin() + 10, parsed.idm.begin());
    std::size_t offset = 10;
    if (!readU16(bytes, offset, parsed.service_code) ||
        !readU16(bytes, offset, parsed.block_number) ||
        !readU24(bytes, offset, parsed.wcnt) ||
        !readMac(bytes, offset, parsed.mac) ||
        offset != bytes.size() ||
        !validWcnt(parsed.wcnt)) {
        return false;
    }
    out = parsed;
    return true;
}

}  // namespace felica
