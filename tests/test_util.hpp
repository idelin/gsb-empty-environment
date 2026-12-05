#pragma once

#include "iso9660scan/iso9660_scan.hpp"
#include "test_framework.hpp"

#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

namespace testutil {

inline const iso9660scan::Finding* find_rule(const iso9660scan::ScanResult& result,
                                              const std::string& rule) {
    return result.first(rule);
}

inline const std::string* evidence_value(const iso9660scan::Finding& finding,
                                         const std::string& key) {
    for (const auto& entry : finding.evidence) {
        if (entry.first == key) return &entry.second;
    }
    return nullptr;
}

inline void require_clean(const iso9660scan::ScanResult& result) {
    if (!result.findings.empty()) {
        throw testfw::TestFailure("expected no findings but got:\n" + result.report_text());
    }
}

inline std::string temp_path(const std::string& file_name) {
    const char* directory = std::getenv("TMPDIR");
    if (directory != nullptr && *directory != '\0') {
        return std::string(directory) + "/" + file_name;
    }
    return "./" + file_name;
}

inline void write_file(const std::string& path, const std::vector<std::uint8_t>& data) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) throw testfw::TestFailure("cannot open " + path);
    if (!data.empty()) {
        file.write(reinterpret_cast<const char*>(data.data()),
                   static_cast<std::streamsize>(data.size()));
    }
    if (!file) throw testfw::TestFailure("cannot write " + path);
}

}  // namespace testutil
