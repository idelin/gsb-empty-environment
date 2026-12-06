// Minimal embedding example: an ingress front-end decodes one untrusted AMF3
// message with hostile budgets, inspects the result, and maps every rejection
// to a stable error code for the access layer.

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "amf3/amf3.hpp"

namespace {

std::vector<std::uint8_t> hexToBytes(const std::string& hex) {
    std::vector<std::uint8_t> bytes;
    if (!amf3::hexDecode(hex, bytes)) {
        throw std::invalid_argument("bad hex");
    }
    return bytes;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string hex = (argc > 1) ? argv[1]
                                         : "0905010a1301037604050a010409";
    const std::vector<std::uint8_t> message = hexToBytes(hex);

    // Hostile ingress profile: tight depth/node/member/trait/payload budgets.
    amf3::ParseOptions options = amf3::ParseOptions::hostile();
    // The task contract uses the streaming marker table (Dictionary = 0x11).
    options.dialect = amf3::Dialect::Streaming;

    const amf3::ParseOutcome outcome = amf3::parseSafe(message, options);
    if (!outcome.ok) {
        std::cerr << "blocked AMF3 message: " << outcome.error.describe() << "\n";
        return 1;
    }

    std::cout << "accepted AMF3 value (" << outcome.consumed << " bytes):\n";
    std::string rendered = amf3::dumpValue(outcome.value);
    if (rendered.empty() || rendered.back() != '\n') rendered.push_back('\n');
    std::cout << rendered;
    return 0;
}
