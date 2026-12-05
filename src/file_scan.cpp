#include "szguard/sevenzip_guard.hpp"

#include <fstream>
#include <vector>

namespace szguard {

Report scanFile(const std::string& path, const Limits& limits) {
    Report report;
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        report.issues.push_back(Issue{
            IssueCode::IoError, Severity::Error,
            "cannot open archive file: " + path, 0, 0});
        report.accepted = false;
        return report;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff length = file.tellg();
    if (length < 0) {
        report.issues.push_back(Issue{
            IssueCode::IoError, Severity::Error,
            "cannot determine size of archive file: " + path, 0, 0});
        report.accepted = false;
        return report;
    }
    file.seekg(0, std::ios::beg);

    std::vector<uint8_t> buffer(static_cast<std::size_t>(length));
    if (length > 0) {
        file.read(reinterpret_cast<char*>(buffer.data()), length);
        if (!file) {
            report.issues.push_back(Issue{
                IssueCode::IoError, Severity::Error,
                "failed reading archive file: " + path, 0, 0});
            report.accepted = false;
            return report;
        }
    }
    return scanBytes(buffer.data(), buffer.size(), limits);
}

}  // namespace szguard
