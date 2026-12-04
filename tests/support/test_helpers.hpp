#ifndef CRAMFS_GUARD_TEST_HELPERS_HPP
#define CRAMFS_GUARD_TEST_HELPERS_HPP

#include "cramfs_guard/cramfs_guard.hpp"
#include "image_builder.hpp"
#include "test_framework.hpp"

#include <cstdlib>
#include <fstream>
#include <ostream>
#include <string>
#include <vector>

namespace cramfs_guard {

inline std::ostream& operator<<(std::ostream& out, Severity severity) {
    return out << severityName(severity);
}

}  // namespace cramfs_guard

namespace cramfs_test {

inline const cramfs_guard::Issue* requireIssue(
    const cramfs_guard::Report& report, cramfs_guard::IssueCode code) {
    const cramfs_guard::Issue* issue = report.find(code);
    if (issue == nullptr) {
        throw testfw::AssertionError(
            std::string("expected issue ") + cramfs_guard::issueCodeName(code) +
            " but report was:\n" + report.toText());
    }
    return issue;
}

inline void assertPasses(const cramfs_guard::Report& report) {
    if (!report.acceptable(false)) {
        throw testfw::AssertionError(
            "expected valid image to pass but report was:\n" +
            report.toText());
    }
}

inline std::string tempFilePath(const std::string& name) {
    const char* directory = std::getenv("TMPDIR");
    if (directory == nullptr || *directory == '\0') directory = ".";
    return std::string(directory) + "/" + name;
}

inline void writeBytesFile(const std::string& path,
                           const std::vector<std::uint8_t>& bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file.is_open()) {
        throw testfw::AssertionError("cannot write temp file: " + path);
    }
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
}

}  // namespace cramfs_test

#endif
