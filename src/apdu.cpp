#include "calypso/apdu.hpp"

#include <sstream>

namespace calypso {

namespace {

std::size_t decodeShortLe(Byte value) {
    return value == 0 ? 256U : static_cast<std::size_t>(value);
}

CommandApdu baseCommand(const Bytes& frame) {
    CommandApdu command;
    command.cla = frame[0];
    command.ins = frame[1];
    command.p1 = frame[2];
    command.p2 = frame[3];
    return command;
}

std::optional<CommandApdu> parseShortForm(const Bytes& frame) {
    if (frame.size() == 5) {
        CommandApdu command = baseCommand(frame);
        command.le = decodeShortLe(frame[4]);
        return command;
    }
    if (frame.size() < 6) return std::nullopt;

    const std::size_t lc = frame[4];
    std::size_t position = 5;
    if (lc > frame.size() - position) return std::nullopt;

    CommandApdu command = baseCommand(frame);
    command.data.assign(frame.begin() + static_cast<std::ptrdiff_t>(position),
                        frame.begin() + static_cast<std::ptrdiff_t>(position + lc));
    position += lc;
    const std::size_t remaining = frame.size() - position;

    if (remaining == 0) return command;
    if (remaining == 1) {
        command.le = decodeShortLe(frame[position]);
        return command;
    }
    if (remaining == 3 && frame[position] == 0x00) {
        const std::uint16_t raw = readBeU16(frame.data() + position + 1);
        command.extended_le = true;
        command.le = raw == 0 ? 65536U : static_cast<std::size_t>(raw);
        return command;
    }
    return std::nullopt;
}

std::optional<CommandApdu> parseExtendedLcForm(const Bytes& frame) {
    if (frame.size() < 7 || frame[4] != 0x00) return std::nullopt;

    const std::uint16_t lc = readBeU16(frame.data() + 5);
    std::size_t position = 7;
    if (static_cast<std::size_t>(lc) > frame.size() - position) return std::nullopt;

    CommandApdu command = baseCommand(frame);
    command.extended_lc = true;
    command.data.assign(frame.begin() + static_cast<std::ptrdiff_t>(position),
                        frame.begin() + static_cast<std::ptrdiff_t>(position + lc));
    position += lc;
    const std::size_t remaining = frame.size() - position;

    if (remaining == 0) return command;
    if (remaining == 1) {
        command.le = decodeShortLe(frame[position]);
        return command;
    }
    if (remaining == 3 && frame[position] == 0x00) {
        const std::uint16_t raw = readBeU16(frame.data() + position + 1);
        command.extended_le = true;
        command.le = raw == 0 ? 65536U : static_cast<std::size_t>(raw);
        return command;
    }
    return std::nullopt;
}

std::optional<CommandApdu> parseExtendedLeOnly(const Bytes& frame) {
    if (frame.size() != 7 || frame[4] != 0x00) return std::nullopt;
    CommandApdu command = baseCommand(frame);
    command.extended_le = true;
    const std::uint16_t raw = readBeU16(frame.data() + 5);
    command.le = raw == 0 ? 65536U : static_cast<std::size_t>(raw);
    return command;
}

}  // namespace

Bytes CommandApdu::encode() const {
    if (data.size() > 65535) {
        throw CalypsoError(ErrorCode::InvalidArgument, "APDU data exceeds 65535 bytes");
    }
    if (le.has_value() && (*le < 1 || *le > 65536)) {
        throw CalypsoError(ErrorCode::InvalidArgument, "APDU Le must be in [1, 65536]");
    }

    Bytes frame{cla, ins, p1, p2};
    frame.reserve(4 + data.size() + 5);

    if (extended_lc || !data.empty()) {
        if (!extended_lc && data.size() <= 255) {
            frame.push_back(static_cast<Byte>(data.size()));
        } else {
            frame.push_back(0x00);
            frame.push_back(static_cast<Byte>((data.size() >> 8) & 0xFF));
            frame.push_back(static_cast<Byte>(data.size() & 0xFF));
        }
    }
    frame.insert(frame.end(), data.begin(), data.end());

    if (le.has_value()) {
        if (!extended_le && *le <= 256) {
            frame.push_back(*le == 256 ? Byte{0x00} : static_cast<Byte>(*le));
        } else {
            const std::size_t raw = *le % 65536;
            frame.push_back(0x00);
            frame.push_back(static_cast<Byte>((raw >> 8) & 0xFF));
            frame.push_back(static_cast<Byte>(raw & 0xFF));
        }
    }
    return frame;
}

CommandApdu CommandApdu::decode(const Bytes& frame) {
    return decode(frame.data(), frame.size());
}

CommandApdu CommandApdu::decode(const Byte* frame, std::size_t size) {
    if (frame == nullptr || size < 4) {
        throw CalypsoError(ErrorCode::TruncatedApdu, "command APDU is shorter than CLA/INS/P1/P2");
    }

    const Bytes view(frame, frame + size);
    if (size == 4) return baseCommand(view);

    if (auto extended_lc = parseExtendedLcForm(view); extended_lc.has_value()) {
        return *extended_lc;
    }
    if (auto short_form = parseShortForm(view); short_form.has_value()) {
        return *short_form;
    }
    if (auto extended_le = parseExtendedLeOnly(view); extended_le.has_value()) {
        return *extended_le;
    }

    throw CalypsoError(ErrorCode::TruncatedApdu,
                       "command APDU length/Lc/Le structure is truncated or inconsistent: " +
                           hexEncode(view));
}

Bytes ResponseApdu::encode() const {
    Bytes frame = data;
    frame.push_back(sw1());
    frame.push_back(sw2());
    return frame;
}

ResponseApdu ResponseApdu::decode(const Bytes& frame) {
    return decode(frame.data(), frame.size());
}

ResponseApdu ResponseApdu::decode(const Byte* frame, std::size_t size) {
    if (frame == nullptr || size < 2) {
        throw CalypsoError(ErrorCode::TruncatedApdu, "response APDU is missing SW1/SW2");
    }
    ResponseApdu response;
    response.data.assign(frame, frame + size - 2);
    response.sw = readBeU16(frame + size - 2);
    return response;
}

std::string apduDescribe(const Bytes& frame) {
    std::ostringstream stream;
    stream << hexEncode(frame);
    return stream.str();
}

}  // namespace calypso
