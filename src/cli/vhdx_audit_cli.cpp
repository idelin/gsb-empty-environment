#include <iostream>
#include <string>

#include "vhdx_audit/audit.hpp"

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: vhdx-audit <image.vhdx>\n"
                     "VHDX 1.0 static admission auditor (C++17, standard library).\n";
        return 2;
    }

    const std::string path = argv[1];
    const vhdx_audit::AuditReport report = vhdx_audit::auditFile(path);
    std::cout << report.summary();

    std::cout << "active header copy: " << report.activeHeader
              << ", active region table copy: " << report.activeRegionTable << '\n';
    if (report.metadata.hasFileParameters) {
        std::cout << "blockSize=" << report.metadata.blockSize
                  << " logicalSector=" << report.metadata.logicalSectorSize
                  << " physicalSector=" << report.metadata.physicalSectorSize
                  << " virtualDiskSize=" << report.metadata.virtualDiskSize
                  << " hasParent=" << (report.metadata.hasParent ? 1 : 0)
                  << " chunkRatio=" << report.bat.chunkRatio << '\n';
    }

    return report.accepted() ? 0 : 1;
}
