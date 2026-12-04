#include "nalu.hpp"

namespace hevc_guard::detail {

std::vector<StartCode> scanStartCodes(const std::uint8_t* data, std::size_t size) {
    std::vector<StartCode> codes;
    std::size_t i = 0;
    while (i < size) {
        // Prefer the 4-byte form 00 00 00 01.
        if (i + 4 <= size && data[i] == 0x00 && data[i + 1] == 0x00 &&
            data[i + 2] == 0x00 && data[i + 3] == 0x01) {
            codes.push_back({i, 4});
            i += 4;
            continue;
        }
        // Three-byte form 00 00 01.
        if (i + 3 <= size && data[i] == 0x00 && data[i + 1] == 0x00 &&
            data[i + 2] == 0x01) {
            codes.push_back({i, 3});
            i += 3;
            continue;
        }
        ++i;
    }
    return codes;
}

bool decodeNaluHeader(const std::uint8_t* p,
                      std::size_t available,
                      NaluRecord& record) {
    if (available < 2) {
        return false;
    }
    const std::uint8_t byte0 = p[0];
    const std::uint8_t byte1 = p[1];

    record.forbiddenZeroBit = static_cast<std::uint8_t>((byte0 >> 7) & 0x1u);
    record.nalUnitType = static_cast<std::uint8_t>((byte0 >> 1) & 0x3Fu);
    // nuh_layer_id is 6 bits: MSB lives in bit 0 of byte0, low 5 in byte1[7:3].
    record.nuhLayerId = static_cast<std::uint8_t>(
        (((byte0 & 0x01u) << 5) | ((byte1 >> 3) & 0x1Fu)));
    record.nuhTemporalIdPlus1 = static_cast<std::uint8_t>(byte1 & 0x07u);
    record.headerPresent = true;
    return true;
}

std::vector<std::uint8_t> unescapeRbsp(const std::uint8_t* payload,
                                       std::size_t payloadSize,
                                       ParseContext& ctx) {
    std::vector<std::uint8_t> rbsp;
    rbsp.reserve(payloadSize);

    std::size_t i = 0;
    while (i < payloadSize) {
        if (i + 2 < payloadSize && payload[i] == 0x00 &&
            payload[i + 1] == 0x00 && payload[i + 2] == 0x03) {
            // Every 00 00 03 marker must be followed by a byte in 0x00..0x03.
            if (i + 3 >= payloadSize) {
                ctx.report(FindingCode::IllegalEmulationPrevention,
                            "truncated emulation prevention sequence "
                            "00 00 03 at end of NALU payload");
                rbsp.push_back(0x00);
                rbsp.push_back(0x00);
                i += 3;
                continue;
            }
            const std::uint8_t follow = payload[i + 3];
            if (follow > 0x03) {
                ctx.bitOffset = i * 8;
                ctx.report(
                    FindingCode::IllegalEmulationPrevention,
                    "illegal emulation prevention byte: 00 00 03 followed by " +
                        hexByte(follow) +
                        " at payload offset " + std::to_string(i) +
                        " (the following byte must be 0x00..0x03)");
            }
            // Remove only the prevention 0x03. The two leading zeros are the
            // RBSP bytes; the following byte is left for the next iteration so
            // chained markers inside long zero runs stay in sync.
            rbsp.push_back(0x00);
            rbsp.push_back(0x00);
            i += 3;
        } else {
            rbsp.push_back(payload[i]);
            ++i;
        }
    }
    return rbsp;
}

void auditBareStartCode(const std::vector<std::uint8_t>& rbsp,
                        ParseContext& ctx) {
    for (std::size_t i = 0; i + 2 < rbsp.size(); ++i) {
        if (rbsp[i] == 0x00 && rbsp[i + 1] == 0x00 && rbsp[i + 2] == 0x01) {
            ctx.bitOffset = i * 8;
            ctx.report(FindingCode::BareStartCodeInRbsp,
                       "unescaped RBSP contains a bare Annex-B start code "
                       "00 00 01 at RBSP offset " +
                           std::to_string(i) +
                           "; this can split parsing and diverge between "
                           "NALU and RBSP layers");
            return;
        }
    }
}

}  // namespace hevc_guard::detail
