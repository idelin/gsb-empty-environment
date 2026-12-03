// Minimal command-line demonstration of the lorawan11 security component.
//
//   lorawan11_verify <frame-hex> [--key <hex32>]
//                                [--fkey <hex32> --skey <hex32>]
//                                [--dr <0..15>] [--ch <0..255>]
//                                [--conf <0..65535>]
//
// With --key the full legacy B0 MIC is verified (LoRaWAN 1.0.x NwkSKey or
// the single-key interop path). With both --fkey and --skey the LoRaWAN 1.1
// dual uplink MIC halves are verified separately. Without keys the tool only
// parses and reports the MHDR/FHDR structure.
#include "lorawan11/lorawan11.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace lorawan11;

namespace {

std::vector<uint8_t> hexDecode(const std::string& text) {
    std::string clean;
    for (char c : text) {
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
            (c >= 'A' && c <= 'F')) {
            clean.push_back(c);
        }
    }
    std::vector<uint8_t> out;
    for (std::size_t i = 0; i + 1 < clean.size(); i += 2) {
        out.push_back(static_cast<uint8_t>(
            std::strtoul(clean.substr(i, 2).c_str(), nullptr, 16)));
    }
    return out;
}

Key128 keyDecode(const std::string& text) {
    const std::vector<uint8_t> bytes = hexDecode(text);
    Key128 key{};
    for (std::size_t i = 0; i < 16 && i < bytes.size(); ++i) key[i] = bytes[i];
    return key;
}

void printHex(const char* label, const uint8_t* data, std::size_t n) {
    std::printf("%s", label);
    for (std::size_t i = 0; i < n; ++i) std::printf("%02x", data[i]);
    std::printf("\n");
}

void usage(const char* argv0) {
    std::printf("usage: %s <frame-hex> [--key HEX] "
                "[--fkey HEX --skey HEX] [--dr N] [--ch N] [--conf N]\n",
                argv0);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        usage(argv[0]);
        return 2;
    }

    const std::vector<uint8_t> frame = hexDecode(argv[1]);
    std::string keyHex, fKeyHex, sKeyHex;
    int dr = 0, ch = 0, conf = 0;
    for (int i = 2; i + 1 < argc; i += 2) {
        const std::string flag = argv[i];
        const std::string value = argv[i + 1];
        if (flag == "--key") keyHex = value;
        else if (flag == "--fkey") fKeyHex = value;
        else if (flag == "--skey") sKeyHex = value;
        else if (flag == "--dr") dr = std::atoi(value.c_str());
        else if (flag == "--ch") ch = std::atoi(value.c_str());
        else if (flag == "--conf") conf = std::atoi(value.c_str());
        else {
            std::printf("unknown argument: %s\n", flag.c_str());
            usage(argv[0]);
            return 2;
        }
    }

    const FrameParseResult parsed = parseDataFrame(frame.data(), frame.size());
    if (!parsed.ok()) {
        std::printf("frame parse failed: %s (%d)\n",
                    statusToString(parsed.status),
                    static_cast<int>(parsed.status));
        return 1;
    }
    const ParsedFrame& f = parsed.frame;
    std::printf("MHDR: 0x%02x mtype=%s major=%u\n", f.mhdr.raw,
                mtypeToString(f.mhdr.mtype), f.mhdr.major);
    std::printf("FHDR: DevAddr=%08x FCtrl=0x%02x dir=%s ACK=%d ADR=%d "
                "FOptsLen=%u FCnt16=%u\n",
                f.fhdr.devAddr, f.fhdr.fctrl.raw,
                f.fhdr.fctrl.fDir ? "downlink" : "uplink",
                f.fhdr.fctrl.ack ? 1 : 0, f.fhdr.fctrl.adr ? 1 : 0,
                f.fhdr.fctrl.foptsLen, f.fhdr.fcnt16);
    if (f.hasFPort) std::printf("FPort=%u\n", f.fPort);
    printHex("MIC:  ", f.mic.data(), 4);

    // One-shot CLI treats the carried 16-bit counter as the full counter;
    // the library's ReplayWindow provides the wrap-aware 32-bit restoration
    // for long-lived sessions.
    const uint32_t fcnt32 = f.fhdr.fcnt16;
    bool verified = true;

    if (!keyHex.empty()) {
        const Key128 key = keyDecode(keyHex);
        const bool ok = verifyDataMicB0(
            key, f.fhdr.fctrl.direction(), f.fhdr.devAddr, fcnt32,
            f.message, f.mic);
        std::printf("legacy B0 MIC (%s): %s\n", keyHex.c_str(),
                    ok ? "VALID" : "INVALID");
        verified = verified && ok;
    }

    if (!fKeyHex.empty() && !sKeyHex.empty()) {
        const Key128 fKey = keyDecode(fKeyHex);
        const Key128 sKey = keyDecode(sKeyHex);
        UplinkMicParams params;
        params.confFcnt = static_cast<uint16_t>(conf);
        params.txDr = static_cast<uint8_t>(dr);
        params.txCh = static_cast<uint8_t>(ch);
        params.direction = f.fhdr.fctrl.direction();
        params.devAddr = f.fhdr.devAddr;
        params.fcntUp = fcnt32;
        const DualMicCheck check =
            verifyUplinkDualMic(fKey, sKey, params, f.message, f.mic);
        std::printf("forwarding half (FNwkSIntKey/B0): %s\n",
                    check.forwardingValid ? "VALID" : "INVALID");
        std::printf("service half (SNwkSIntKey/B1):   %s\n",
                    check.serviceValid ? "VALID" : "INVALID");
        verified = verified && check.bothValid();
    }

    if (keyHex.empty() && (fKeyHex.empty() || sKeyHex.empty())) {
        std::printf("parsed only; supply --key or --fkey/--skey to verify MIC\n");
    }
    return verified ? 0 : 1;
}
