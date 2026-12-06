#include "ptp_security/ptp_security.hpp"

#include <iostream>

using namespace ptpsec;

int main() {
    PortIdentity master;
    master.clock_identity = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
    master.port_number = 1;

    SecurityAssociation association;
    association.domain_number = 0;
    association.spp = 7;
    association.algorithm = MacAlgorithm::HmacSha256_128;
    association.icv_length = 16;
    association.keys.push_back(KeyMaterial{1, fromHex("000102030405060708090a0b0c0d0e0f")});

    PtpSecurityEngine sender;
    PtpSecurityEngine receiver;
    if (!sender.keyStore().addSecurityAssociation(association) ||
        !receiver.keyStore().addSecurityAssociation(association)) {
        std::cerr << "failed to install security association\n";
        return 2;
    }

    PtpPacketBuilder announce(static_cast<std::uint8_t>(PtpMessageType::Announce),
                              0, 1, master);
    announce.messageBody(PtpPacketBuilder::announceBody());

    SealOutcome sealed = sender.sealPacket(announce, SealOptions{7, 1});
    if (!sealed.ok) {
        std::cerr << "sealing failed: " << sealed.error << '\n';
        return 2;
    }

    VerifyResult verified = receiver.verifyImmediate(sealed.packet);
    std::cout << "secured Announce: " << statusName(verified.status)
              << " authenticated=" << (verified.authenticated ? "true" : "false") << '\n';

    const ByteVector plaintext = PtpPacketBuilder(
        static_cast<std::uint8_t>(PtpMessageType::Announce), 0, 2, master)
        .messageBody(PtpPacketBuilder::announceBody())
        .build();
    VerifyResult plaintext_result = receiver.verifyImmediate(plaintext);
    std::cout << "plaintext Announce: " << statusName(plaintext_result.status) << '\n';

    return verified.authenticated &&
           plaintext_result.status == Status::PlaintextMessageRejected ? 0 : 1;
}
