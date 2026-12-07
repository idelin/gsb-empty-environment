#include "pkmv2/engine.hpp"

#include <algorithm>
#include <iostream>
#include <memory>
#include <optional>
#include <string>

using namespace pkmv2;

namespace {

bool check(const Status& status, const std::string& label) {
    if (!status.ok()) {
        std::cerr << "FAIL " << label << ": " << toString(status.code)
                  << " " << status.detail << '\n';
        return false;
    }
    std::cout << "PASS " << label << '\n';
    return true;
}

bool expectError(const Status& status, Error expected, const std::string& label) {
    if (status.code != expected) {
        std::cerr << "FAIL " << label << ": expected " << toString(expected)
                  << ", got " << toString(status.code) << " " << status.detail << '\n';
        return false;
    }
    std::cout << "PASS " << label << " (" << toString(expected) << ")\n";
    return true;
}

EngineConfig demoConfig(Role role,
                        const std::shared_ptr<Clock>& clock,
                        std::uint64_t seed) {
    EngineConfig config;
    config.role = role;
    config.akId = makeBytes("AKID-DEMO-0001");
    const Bytes akBytes = fromHex("00112233445566778899aabbccddeeff");
    if (akBytes.size() != kAes128KeySize) {
        throw std::runtime_error("bad demo AK");
    }
    std::copy(akBytes.begin(), akBytes.end(), config.ak.begin());
    config.clock = clock;
    config.random = std::make_shared<DeterministicRandom>(seed);
    config.replayWindowBits = 32;
    return config;
}

}  // namespace

int main() {
    const std::uint16_t said = 0x0101;
    auto clock = std::make_shared<ManualClock>(1'700'000'000'000ULL);
    Pkmv2Engine ms(demoConfig(Role::Ms, clock, 0xD00D));
    Pkmv2Engine bs(demoConfig(Role::Bs, clock, 0xBEEF));

    bool ok = true;

    ControlMessage challenge;
    ok &= check(bs.startChallenge(said, challenge), "BS sends SA-TEK-Challenge");
    std::cout << "  challenge CMAC=" << toHex(challenge.mac) << '\n';

    std::optional<ControlMessage> reply;
    ok &= check(ms.handleControl(challenge, reply), "MS verifies challenge CMAC");
    const ControlMessage request = *reply;
    ok &= check(bs.handleControl(request, reply), "BS verifies request and returns Response");
    const ControlMessage response = *reply;
    ok &= check(ms.handleControl(response, reply), "MS installs isolated dual TEK slots");

    const Bytes plaintext = makeBytes("PKMv2 demo: encrypted MAC SDU");
    DataFrame frame;
    frame.said = said;
    frame.eks = 0;
    frame.direction = Direction::Uplink;
    frame.macHeaderAad = makeBytes("demo MAC header");
    ok &= check(ms.protect(frame, plaintext), "MS protects uplink frame with AES-CCM");
    std::cout << "  wire PN=0x" << std::hex << frame.wirePn << std::dec
              << " sealed=" << frame.sealedPayload.size() << " bytes\n";

    Bytes decrypted;
    ok &= check(bs.unprotect(frame, decrypted), "BS authenticates and decrypts frame");
    ok &= (decrypted == plaintext);
    ok &= expectError(bs.unprotect(frame, decrypted), Error::PnReplay,
                      "replayed historical PN is rejected");

    ControlMessage keyRequest;
    ok &= check(ms.buildKeyRequest(said, keyRequest), "MS sends Key-Request");
    ok &= check(bs.handleControl(keyRequest, reply), "BS returns Key-Reply with next EKS");
    const ControlMessage keyReply = *reply;
    ok &= check(ms.handleControl(keyReply, reply), "MS atomically switches EKS slot");
    std::cout << "  active EKS rotated to " << static_cast<int>(keyReply.eks) << '\n';

    DataFrame rotated;
    rotated.said = said;
    rotated.eks = keyReply.eks;
    rotated.direction = Direction::Uplink;
    ok &= check(ms.protect(rotated, plaintext), "traffic uses new EKS/TEK epoch");
    ok &= check(bs.unprotect(rotated, decrypted), "BS accepts rotated frame");

    clock->advance(300001);
    ok &= check(bs.expireSlots(), "overlap slot expires and is wiped");
    ok &= expectError(bs.unprotect(frame, decrypted), Error::EksExpired,
                      "old EKS cannot be resurrected");

    if (!ok) {
        std::cerr << "PKMv2 demo completed with failures\n";
        return 1;
    }
    std::cout << "PKMv2 demo completed successfully\n";
    return 0;
}
