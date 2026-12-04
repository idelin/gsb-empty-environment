#include "pana/avp.hpp"

#include <algorithm>

namespace pana {

namespace {

std::size_t alignUp4(std::size_t value) {
    return (value + AVP_ALIGNMENT - 1) & ~(AVP_ALIGNMENT - 1);
}

}  // namespace

std::size_t Avp::wireSize() const {
    const std::size_t headerSize =
        AVP_BASE_HEADER_SIZE + (vendor() ? AVP_VENDOR_ID_SIZE : 0);
    return alignUp4(headerSize + value.size());
}

Bytes Avp::encode() const {
    if (value.size() > 0xFFFFu) {
        fail(PanaError::EncodingFailure, "AVP value exceeds 16-bit length field");
    }
    if (hasReservedFlagBits()) {
        fail(PanaError::BadVendorFlag, "AVP flags carry reserved bits");
    }

    Bytes out;
    const std::size_t headerSize =
        AVP_BASE_HEADER_SIZE + (vendor() ? AVP_VENDOR_ID_SIZE : 0);
    out.reserve(alignUp4(headerSize + value.size()));

    writeBe32(out, code);
    out.push_back(flags);
    out.push_back(0x00);  // Reserved byte
    writeBe16(out, static_cast<std::uint16_t>(value.size()));
    if (vendor()) {
        writeBe32(out, vendorId);
    }
    out.insert(out.end(), value.begin(), value.end());

    const std::size_t padded = alignUp4(out.size());
    while (out.size() < padded) {
        out.push_back(0x00);  // alignment padding MUST be zero
    }
    return out;
}

std::uint32_t Avp::asU32() const {
    if (value.size() != 4) {
        fail(PanaError::BadAvpLength,
             "u32 AVP code " + std::to_string(code) + " has value length " +
                 std::to_string(value.size()) + " (expected 4)");
    }
    return readBe32(value.data());
}

Avp Avp::u32Value(std::uint32_t code, std::uint32_t value, bool vendor,
                 std::uint32_t vendorId) {
    Avp avp;
    avp.code = code;
    avp.flags = vendor ? AVP_FLAG_VENDOR : 0x00;
    avp.vendorId = vendorId;
    avp.value = makeBe32(value);
    return avp;
}

Avp Avp::octetValue(std::uint32_t code, Bytes value, bool vendor,
                    std::uint32_t vendorId) {
    Avp avp;
    avp.code = code;
    avp.flags = vendor ? AVP_FLAG_VENDOR : 0x00;
    avp.vendorId = vendorId;
    avp.value = std::move(value);
    return avp;
}

Avp parseAvp(const Byte* data, std::size_t regionLength, std::size_t& consumed) {
    consumed = 0;
    if (regionLength < AVP_BASE_HEADER_SIZE) {
        fail(PanaError::Truncated, "AVP header truncated");
    }

    Avp avp;
    avp.code = readBe32(data + 0);
    avp.flags = data[4];
    const Byte reservedByte = data[5];
    const std::uint16_t valueLength = readBe16(data + 6);

    if (avp.hasReservedFlagBits()) {
        fail(PanaError::BadVendorFlag,
             "AVP code " + std::to_string(avp.code) + " sets reserved flag bits");
    }
    if (reservedByte != 0x00) {
        fail(PanaError::BadAvpReserved,
             "AVP code " + std::to_string(avp.code) + " has nonzero Reserved byte");
    }

    const std::size_t vendorHeader = avp.vendor() ? AVP_VENDOR_ID_SIZE : 0;
    const std::size_t valueOffset = AVP_BASE_HEADER_SIZE + vendorHeader;

    if (avp.vendor()) {
        if (regionLength < AVP_BASE_HEADER_SIZE + AVP_VENDOR_ID_SIZE) {
            fail(PanaError::BadVendorFlag,
                 "vendor AVP code " + std::to_string(avp.code) + " lacks Vendor-Id");
        }
        avp.vendorId = readBe32(data + AVP_BASE_HEADER_SIZE);
    }

    const std::size_t valueEnd = valueOffset + valueLength;
    if (valueEnd > regionLength) {
        fail(PanaError::BadAvpLength,
             "AVP code " + std::to_string(avp.code) + " length " +
                 std::to_string(valueLength) + " overruns AVP list");
    }

    const std::size_t paddedStride = alignUp4(valueEnd);
    if (paddedStride > regionLength) {
        fail(PanaError::BadAvpLength,
             "AVP code " + std::to_string(avp.code) + " alignment padding overruns list");
    }

    // Padding bytes between the value end and the next 4-byte boundary must be zero.
    for (std::size_t i = valueEnd; i < paddedStride; ++i) {
        if (data[i] != 0x00) {
            fail(PanaError::BadAvpPadding,
                 "AVP code " + std::to_string(avp.code) +
                     " carries nonzero alignment padding");
        }
    }

    avp.value.assign(data + valueOffset, data + valueOffset + valueLength);
    consumed = paddedStride;
    return avp;
}

std::vector<Avp> parseAvpList(const Byte* data, std::size_t length) {
    std::vector<Avp> avps;
    std::size_t offset = 0;
    while (offset < length) {
        std::size_t consumed = 0;
        Avp avp = parseAvp(data + offset, length - offset, consumed);
        if (consumed == 0) {
            fail(PanaError::BadAvpLength, "AVP parser made no progress");
        }
        avps.push_back(std::move(avp));
        offset += consumed;
    }
    return avps;
}

std::vector<Avp> parseAvpList(const Bytes& data) {
    return parseAvpList(data.data(), data.size());
}

const Avp* findAvp(const std::vector<Avp>& avps, std::uint32_t code) {
    for (const Avp& avp : avps) {
        if (avp.code == code) {
            return &avp;
        }
    }
    return nullptr;
}

Avp* findAvpMutable(std::vector<Avp>& avps, std::uint32_t code) {
    for (Avp& avp : avps) {
        if (avp.code == code) {
            return &avp;
        }
    }
    return nullptr;
}

}  // namespace pana
