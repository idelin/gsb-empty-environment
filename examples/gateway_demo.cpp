// Compact gateway RX/TX walkthrough for the embeddable CANsec library.
// Build with: make demo   (or add the target via CMake).

#include "cansec/cansec.hpp"

#include <cstdint>
#include <iostream>

using namespace cansec;

namespace {

ByteVec demoKey(std::size_t length, std::uint8_t seed) {
    ByteVec key(length);
    for (std::size_t i = 0; i < length; ++i) {
        key[i] = static_cast<Byte>(static_cast<unsigned>(seed) + i * 13u + (i * i) % 7u);
    }
    return key;
}

NonceSalt demoSalt(std::uint8_t base) {
    NonceSalt salt{};
    for (std::size_t i = 0; i < salt.size(); ++i) salt[i] = static_cast<Byte>(base + i);
    return salt;
}

void report(const char* label, const VerifyResult& result) {
    std::cout << "  " << label << " -> " << toString(result.code)
              << (result.accepted ? " [ACCEPTED, SDU " + std::to_string(result.plaintext.size()) + " B]"
                                  : " [REJECTED]")
              << '\n';
}

}  // namespace

int main() {
    std::cout << "CANsec gateway demo\n";

    PolicyTable policy;
    PolicyRule critical;
    critical.vcid = 10;
    critical.priorityId = 0x123;
    critical.af = 0xAABBCCDD;
    critical.minMode = CipherMode::AuthEnc;  // this domain requires encryption + auth
    critical.pinSci = true;
    critical.requiredSci = 1;
    policy.upsert(critical);

    PolicyRule graftTarget;  // another protected channel used by the graft attempt
    graftTarget.vcid = 11;
    graftTarget.priorityId = 0x123;
    graftTarget.af = 0xAABBCCDD;
    graftTarget.minMode = CipherMode::AuthEnc;
    policy.upsert(graftTarget);

    AesGcmAead aead;
    CanSecProcessor processor(policy, aead, [](const Alarm& alarm) {
        std::cout << "  [ALARM] " << toString(alarm.code) << " vcid=" << static_cast<unsigned>(alarm.vcid)
                  << " sci=" << alarm.sci << " pn=" << alarm.pn << " :: " << alarm.detail << '\n';
    });

    SaConfig sa;
    sa.sci = 1;
    sa.an = 1;
    sa.suite = CipherSuite::Aes128Gcm;
    sa.key = demoKey(16, 0x5A);
    sa.salt = demoSalt(0x10);
    sa.windowWidth = 64;
    if (!processor.installSa(sa)) {
        std::cerr << "failed to install SA\n";
        return 2;
    }

    CanSecSealer transmitter(aead, sa);
    FrameMeta meta;
    meta.vcid = 10;
    meta.priorityId = 0x123;
    meta.af = 0xAABBCCDD;
    meta.sdt = CANSEC_SDT_DEFAULT;
    const ByteVec domainPdu =
        ByteVec{'D', 'O', 'M', 'A', 'I', 'N', '-', 'C', 'T', 'R', 'L', '-', '1', '2', '3', '4'};

    std::cout << "\n[1] Legitimate protected frame\n";
    const auto good = transmitter.sealAtPn(meta, domainPdu, CipherMode::AuthEnc, 1);
    report("PN=1 AUTH-ENC", processor.verify(good.meta, good.payload));

    std::cout << "\n[2] Bus replay of the same captured frame\n";
    report("replayed PN=1", processor.verify(good.meta, good.payload));

    std::cout << "\n[3] Security-header stripping / plaintext downgrade\n";
    FrameMeta plainMeta = meta;
    plainMeta.sdt = 0x00;
    plainMeta.dlc = static_cast<std::uint16_t>(domainPdu.size() - 1);
    report("SDT=0x00 plaintext", processor.verify(plainMeta, domainPdu));

    std::cout << "\n[4] Cross-VCID graft (same payload+tag, metadata rewritten)\n";
    const auto graftSource =
        transmitter.sealAtPn(meta, domainPdu, CipherMode::AuthEnc, 2);
    FrameMeta graftMeta = graftSource.meta;
    graftMeta.vcid = 11;
    report("graft onto VCID=11", processor.verify(graftMeta, graftSource.payload));

    std::cout << "\n[5] PN exhaustion at 0xFFFFFFFF locks the SA\n";
    const auto maxFrame =
        transmitter.sealAtPn(meta, domainPdu, CipherMode::AuthEnc, PN_EXHAUSTION_LIMIT);
    report("PN=0xFFFFFFFF", processor.verify(maxFrame.meta, maxFrame.payload));
    const auto afterMax =
        transmitter.sealAtPn(meta, domainPdu, CipherMode::AuthEnc, PN_EXHAUSTION_LIMIT - 1);
    report("PN=MAX-1 while locked", processor.verify(afterMax.meta, afterMax.payload));

    std::cout << "\n[6] Explicit key rotation to new AN=2 (AES-256) restores service\n";
    SaConfig rotated = sa;
    rotated.an = 2;
    rotated.suite = CipherSuite::Aes256Gcm;
    rotated.key = demoKey(32, 0x5B);
    rotated.salt = demoSalt(0x40);
    if (!processor.rotateSa(1, rotated)) {
        std::cerr << "rotation failed\n";
        return 2;
    }
    CanSecSealer newTransmitter(aead, rotated);
    const auto rotatedFrame =
        newTransmitter.sealAtPn(meta, domainPdu, CipherMode::AuthEnc, 1);
    report("AN=2 PN=1", processor.verify(rotatedFrame.meta, rotatedFrame.payload));

    std::cout << "\nDemo complete: " << processor.alarms().size() << " alarm event(s) logged.\n";
    return 0;
}
