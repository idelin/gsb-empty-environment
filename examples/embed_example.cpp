#include "dicom_guard/dicom_guard.hpp"

#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: embed_example <dicom-part10-file>\n";
        return 2;
    }

    dicom_guard::Options options;
    options.maxNestingDepth = 64;

    const dicom_guard::ScanResult result = dicom_guard::scanFile(argv[1], options);

    std::cout << result.report();
    std::cout << "embed API: completed=" << result.completed
              << " blocked=" << result.blocked
              << " findings=" << result.findings.size()
              << " data_elements=" << result.dataElements
              << " bot_offsets=" << result.botOffsets.size() << '\n';

    return result.blocked ? 1 : 0;
}
