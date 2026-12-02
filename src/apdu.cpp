#include "pivguard/apdu.hpp"

#include <sstream>

namespace pivguard {

std::string ApduResponse::statusHex() const {
    Byte status[2] = {sw1, sw2};
    return toHex(status, 2);
}

VerifyResult parseApduResponse(const Bytes& raw, ApduResponse& response) {
    response = ApduResponse{};
    if (raw.size() < 2) {
        return VerifyResult::failure(
            ErrorCode::ApduTooShort,
            "APDU response must contain at least SW1 SW2",
            "length=" + std::to_string(raw.size()));
    }
    response.sw1 = raw[raw.size() - 2];
    response.sw2 = raw[raw.size() - 1];
    response.data.assign(raw.begin(), raw.end() - 2);
    return VerifyResult::success();
}

Bytes encodeCommandApdu(Byte cla, Byte ins, Byte p1, Byte p2, const Bytes& data) {
    Bytes command;
    command.reserve(5 + data.size() + (data.size() > 255 ? 2 : 0));
    command.push_back(cla);
    command.push_back(ins);
    command.push_back(p1);
    command.push_back(p2);

    if (data.empty()) {
        command.push_back(0x00);  // Lc = 0
        return command;
    }
    if (data.size() <= 0xFF) {
        command.push_back(static_cast<Byte>(data.size()));
    } else {
        // Extended Lc: 0x00 followed by big-endian 16-bit length.
        command.push_back(0x00);
        command.push_back(static_cast<Byte>((data.size() >> 8) & 0xFF));
        command.push_back(static_cast<Byte>(data.size() & 0xFF));
    }
    command.insert(command.end(), data.begin(), data.end());
    return command;
}

Bytes pivDefaultAid() {
    return bytesFromHex("A000000308000010000100");
}

Bytes buildSelectPivAidCommand(const Bytes& pivAid) {
    // SELECT by DF name: CLA=00 INS=A4 P1=04 P2=00, Lc=AID length.
    return encodeCommandApdu(0x00, 0xA4, 0x04, 0x00, pivAid);
}

Bytes buildVerifyPinCommand(const std::string& pin) {
    // VERIFY PIN: INS=20, P1=00, P2=80 (PIV global PIN reference), data=ASCII PIN.
    Bytes pinBytes(pin.data(), pin.data() + pin.size());
    return encodeCommandApdu(0x00, 0x20, 0x00, 0x80, pinBytes);
}

Bytes buildGetChuidCommand() {
    // GET DATA: 00 CB 3F FF 05 5C 03 5F C1 02
    // Tag list 5C contains the 3-byte CHUID object tag 5F C1 02.
    const Bytes data = bytesFromHex("5C035FC102");
    return encodeCommandApdu(0x00, 0xCB, 0x3F, 0xFF, data);
}

}  // namespace pivguard
