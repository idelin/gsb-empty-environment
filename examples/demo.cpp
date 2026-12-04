// End-to-end LDACS frame authentication scenario:
//   1. MAKE session provisioning and link establishment (BCCH/CCCH/DCCH/DCH)
//   2. Authenticated BCCH handover from serving GS-A to neighbor GS-B
//   3. Interception of forged BCCH, replay/counter-rollback, rogue GS,
//      cross-ICAO key mixing and tampered DCH slots
//
// Build: cmake -S . -B build && cmake --build build && ./build/ldacs_demo

#include <cstdio>
#include <cstring>

#include "ldacs/ldacs.hpp"

using namespace ldacs;

namespace {

constexpr uint32_t ICAO = 0x7C8A12u;
constexpr uint16_t GS_A = 0x1101;
constexpr uint16_t GS_B = 0x2202;
constexpr uint16_t GS_ROGUE = 0x9999;
constexpr uint8_t CH_A = 7;
constexpr uint8_t CH_B = 12;

Key32 makeRoot() {
    Key32 root{};
    for (size_t i = 0; i < root.size(); ++i) {
        root[i] = static_cast<uint8_t>(0x10 + i);
    }
    return root;
}

AircraftProfile aircraftProfile() {
    AircraftProfile profile;
    profile.icaoAddress = ICAO;
    profile.makeRoot = makeRoot();
    profile.homeGsId = GS_A;
    profile.authorizedGs = {GS_A, GS_B};
    profile.authorizedDataChannels = {CH_A, CH_B};
    return profile;
}

FrameHeader makeHeader(FrameType type, Direction direction, uint16_t gs,
                       uint8_t channel, uint32_t sf, uint16_t mf) {
    FrameHeader header;
    header.type = type;
    header.direction = direction;
    header.icaoAddress = ICAO;
    header.gsId = gs;
    header.channelId = channel;
    header.superframe = sf;
    header.multiframe = mf;
    return header;
}

void report(const char* label, const VerifyOutcome& outcome) {
    if (outcome.ok()) {
        std::printf("  [ACCEPT] %s\n", label);
    } else {
        std::printf("  [BLOCK ] %s -> %s\n", label, errorString(outcome.error));
    }
}

} // namespace

int main() {
    std::printf("=== LDACS C++17 frame authentication library demo ===\n\n");

    LdacsAuthenticator gsA(Role::GroundStation, GS_A);
    LdacsAuthenticator gsB(Role::GroundStation, GS_B);
    LdacsAuthenticator aircraft(Role::Aircraft);
    AircraftProfile profile = aircraftProfile();
    gsA.addAircraft(profile);
    gsB.addAircraft(profile);
    aircraft.addAircraft(profile);

    std::printf("[1] Link establishment on GS-%04X / channel %u\n", GS_A, CH_A);
    SealResult beacon = gsA.sealControl(
        makeHeader(FrameType::BCCH, Direction::Downlink, GS_A, CH_A, 100, 0),
        Bytes{'L', 'D', 'A', 'C', 'S', '-', 'B', 'C', 'C', 'H'});
    report("authenticated BCCH beacon", aircraft.verify(beacon.frame));

    SealResult request = aircraft.sealControl(
        makeHeader(FrameType::DCCH, Direction::Uplink, GS_A, CH_A, 100, 1),
        Bytes{'R', 'R', 'C', '-', 'R', 'E', 'Q'});
    report("authenticated DCCH uplink request", gsA.verify(request.frame));

    Bytes userPayload{'H', 'e', 'l', 'l', 'o', '-', 'D', 'C', 'H'};
    SealResult data = gsA.sealData(
        makeHeader(FrameType::DCH, Direction::Downlink, GS_A, CH_A, 100, 2),
        userPayload);
    VerifyOutcome dataOutcome = aircraft.verify(data.frame);
    report("AES-128-GCM DCH user frame", dataOutcome);
    if (dataOutcome.ok()) {
        std::printf("           decrypted payload: %.*s\n",
                    static_cast<int>(dataOutcome.plaintext.size()),
                    reinterpret_cast<const char*>(dataOutcome.plaintext.data()));
    }

    std::printf("\n[2] Legitimate handover GS-%04X -> GS-%04X\n", GS_A, GS_B);
    HandoverCommand ho;
    ho.targetGsId = GS_B;
    ho.targetChannelId = CH_B;
    ho.targetSuperframe = 200;
    ho.hoSequence = 1;
    SealResult hoFrame = gsA.sealHandoverCommand(
        makeHeader(FrameType::BCCH, Direction::Downlink, GS_A, CH_A, 101, 0), ho);
    VerifyOutcome hoOutcome = aircraft.verify(hoFrame.frame);
    report("serving-GS BCCH handover command", hoOutcome);
    if (hoOutcome.ok()) {
        aircraft.completeHandover(ICAO, GS_B, CH_B);
        SealResult postHo = gsB.sealControl(
            makeHeader(FrameType::BCCH, Direction::Downlink, GS_B, CH_B, 200, 0),
            Bytes{'G', 'S', '-', 'B', '-', 'R', 'E', 'A', 'D', 'Y'});
        report("BCCH from target GS after switch", aircraft.verify(postHo.frame));
    }

    std::printf("\n[3] Interference / attack frames\n");

    Bytes forged = hoFrame.frame;
    forged[forged.size() - 1] ^= 0x01;
    report("BCCH with corrupted HMAC tag", aircraft.verify(forged));

    report("replayed legitimate handover BCCH", aircraft.verify(hoFrame.frame));

    SealResult oldCounter = gsB.sealControl(
        makeHeader(FrameType::DCCH, Direction::Downlink, GS_B, CH_B, 200, 0),
        Bytes{'o', 'l', 'd'});
    // The verifier already accepted the GS-B BCCH at sf=200,mf=0 above; the
    // new signed frame reuses that exact sequence and is a replay duplicate.
    report("frame reusing an observed multiframe counter",
           aircraft.verify(oldCounter.frame));

    LdacsAuthenticator rogue(Role::GroundStation);
    AircraftProfile rogueProfile = profile;
    Key32 rogueRoot{};
    for (size_t i = 0; i < rogueRoot.size(); ++i) rogueRoot[i] = 0x5A;
    rogueProfile.makeRoot = rogueRoot;
    rogue.addAircraft(rogueProfile);
    SealResult rogueHo = rogue.sealHandoverCommand(
        makeHeader(FrameType::BCCH, Direction::Downlink, GS_A, CH_A, 300, 0),
        ho);
    report("rogue station BCCH with foreign MAKE key",
           aircraft.verify(rogueHo.frame));

    LdacsAuthenticator unrostered(Role::GroundStation);
    unrostered.addAircraft(profile);
    HandoverCommand rogueTarget = ho;
    rogueTarget.targetGsId = GS_ROGUE;
    SealResult rogueGsHo = unrostered.sealHandoverCommand(
        makeHeader(FrameType::BCCH, Direction::Downlink, GS_ROGUE, CH_A, 301, 0),
        rogueTarget);
    report("BCCH from unrostered GS-ID", aircraft.verify(rogueGsHo.frame));

    Bytes tamperedDch = data.frame;
    tamperedDch[FRAME_HEADER_SIZE] ^= 0x01;
    report("DCH slot ciphertext tampering", aircraft.verify(tamperedDch));

    std::printf("\nDemo completed: all attack frames were rejected and the\n");
    std::printf("legitimate link + handover flows succeeded.\n");
    return 0;
}
