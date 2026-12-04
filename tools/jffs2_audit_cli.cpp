#include "jffs2_analyzer.h"

#include <exception>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: jffs2_audit <image> [erase-block-size]\n";
        return 2;
    }

    std::ifstream input(argv[1], std::ios::binary);
    if (!input) {
        std::cerr << "unable to open " << argv[1] << "\n";
        return 2;
    }

    std::vector<std::uint8_t> image((std::istreambuf_iterator<char>(input)),
                                    std::istreambuf_iterator<char>());

    jffs2_audit::Config config;
    if (argc >= 3) {
        try {
            config.eraseBlockSize = static_cast<std::size_t>(std::stoull(argv[2]));
        } catch (const std::exception&) {
            std::cerr << "invalid erase block size: " << argv[2] << "\n";
            return 2;
        }
    }

    const jffs2_audit::Report report = jffs2_audit::analyze(image, config);

    std::cout << "image_size=" << report.imageSize << "\n";
    std::cout << "endianness=" << jffs2_audit::toString(report.endianness) << "\n";
    std::cout << "nodes=" << report.stats.nodeCount << "\n";
    std::cout << "inode_nodes=" << report.stats.inodeNodeCount << "\n";
    std::cout << "dirent_nodes=" << report.stats.direntNodeCount << "\n";
    std::cout << "inodes=" << report.stats.inodeCount << "\n";
    std::cout << "dirents=" << report.stats.direntCount << "\n";
    std::cout << "findings=" << report.findings.size() << "\n";

    for (const jffs2_audit::Finding& finding : report.findings) {
        std::cout << jffs2_audit::toString(finding.severity) << " "
                  << jffs2_audit::toString(finding.code) << " offset=0x" << std::hex
                  << finding.offset << std::dec;
        if (finding.inode != 0) {
            std::cout << " inode=" << finding.inode;
        }
        if (finding.version != 0) {
            std::cout << " version=" << finding.version;
        }
        std::cout << " " << finding.detail << "\n";
    }

    std::cout << "result=" << (report.isSafe() ? "safe" : "rejected") << "\n";
    return report.isSafe() ? 0 : 1;
}
