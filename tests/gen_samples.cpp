// gen_samples.cpp - Emit a small tree of valid and malicious VDI samples into a
// directory (default: $TMPDIR/vdi_audit_samples). Used for CLI/manual checks.
// C++17 standard library only.

#include "vdi_audit/vdi_audit.hpp"
#include "vdi_fixture.hpp"

#include <filesystem>
#include <iostream>
#include <string>

using namespace vdi_audit;
using namespace vdi_fixture;

namespace fs = std::filesystem;

int main(int argc, char** argv) {
    std::string outputDir;
    if (argc >= 2) {
        outputDir = argv[1];
    } else if (const char* tmp = std::getenv("TMPDIR"); tmp != nullptr && *tmp != '\0') {
        outputDir = std::string(tmp) + "/vdi_audit_samples";
    } else {
        outputDir = "vdi_audit_samples";
    }

    std::error_code error;
    fs::create_directories(outputDir, error);
    if (error) {
        std::cerr << "cannot create output directory " << outputDir << ": "
                  << error.message() << "\n";
        return 1;
    }

    auto emit = [&](const Spec& spec) {
        std::string path = outputDir + "/" + spec.name;
        if (!writeBytes(path, buildBytes(spec))) {
            std::cerr << "failed to write " << path << "\n";
            return false;
        }
        std::cout << "wrote " << path << "\n";
        return true;
    };

    // --- Normal samples -----------------------------------------------------
    Spec fixed;
    fixed.name = "ok-fixed.vdi";
    fixed.imageType = 2;
    configureGeometry(fixed, 4, 4096);
    fixed.identityBat = true;
    fixed.createUuid = makeUuidFromSeed(9001);
    emit(fixed);

    Spec dynamic;
    dynamic.name = "ok-dynamic.vdi";
    dynamic.imageType = 1;
    configureGeometry(dynamic, 8, 4096);
    dynamic.bat = {0, 1, 2, kVdiBatFree, kVdiBatFree,
                    kVdiBatFree, kVdiBatFree, kVdiBatFree};
    dynamic.createUuid = makeUuidFromSeed(9002);
    emit(dynamic);

    Spec base;
    base.name = "ok-chain-base.vdi";
    base.imageType = 1;
    configureGeometry(base, 4, 4096);
    base.identityBat = true;
    base.createUuid = makeUuidFromSeed(9101);
    emit(base);

    Spec snap;
    snap.name = "ok-chain-snap.vdi";
    snap.imageType = 3;
    configureGeometry(snap, 4, 4096);
    snap.createUuid = makeUuidFromSeed(9102);
    snap.parentUuid = base.createUuid;
    snap.bat = {0, kVdiBatFree, kVdiBatFree, kVdiBatFree};
    emit(snap);

    Spec current;
    current.name = "ok-chain-current.vdi";
    current.imageType = 3;
    configureGeometry(current, 4, 4096);
    current.createUuid = makeUuidFromSeed(9103);
    current.parentUuid = snap.createUuid;
    current.bat = {0, 1, kVdiBatFree, kVdiBatFree};
    emit(current);

    // --- Malicious samples --------------------------------------------------
    Spec badMagic;
    badMagic.name = "bad-magic.vdi";
    configureGeometry(badMagic, 4, 4096);
    badMagic.patch = [](std::vector<std::uint8_t>& image) {
        image[0] ^= 0xFFu;
    };
    emit(badMagic);

    Spec overlap;
    overlap.name = "bad-region-overlap.vdi";
    configureGeometry(overlap, 4, 4096);
    overlap.offData = kVdiHeaderSize + 8;
    emit(overlap);

    Spec oob;
    oob.name = "bad-bat-oob.vdi";
    configureGeometry(oob, 4, 4096);
    oob.bat = {9, 0, kVdiBatFree, kVdiBatFree};
    emit(oob);

    Spec alias;
    alias.name = "warn-bat-alias.vdi";
    configureGeometry(alias, 4, 4096);
    alias.bat = {0, 0, 1, kVdiBatFree};
    emit(alias);

    Spec cycleA;
    cycleA.name = "bad-cycle-a.vdi";
    cycleA.imageType = 3;
    configureGeometry(cycleA, 2, 4096);
    cycleA.createUuid = makeUuidFromSeed(9201);
    Spec cycleB;
    cycleB.name = "bad-cycle-b.vdi";
    cycleB.imageType = 3;
    configureGeometry(cycleB, 2, 4096);
    cycleB.createUuid = makeUuidFromSeed(9202);
    cycleB.parentUuid = cycleA.createUuid;
    cycleA.parentUuid = cycleB.createUuid;
    emit(cycleA);
    emit(cycleB);

    std::cout << "Samples written to " << outputDir << "\n";
    std::cout << "Try: vdi-audit " << outputDir << "/ok-chain-*.vdi\n";
    return 0;
}
