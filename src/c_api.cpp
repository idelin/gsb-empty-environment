#include "btrfs_guard/c_api.h"

#include "btrfs_guard/btrfs_guard.hpp"

#include <cstdlib>
#include <cstring>
#include <new>
#include <string>

namespace {

char* duplicateString(const std::string& value) {
    char* copy = static_cast<char*>(std::malloc(value.size() + 1U));
    if (copy == nullptr) {
        return nullptr;
    }
    std::memcpy(copy, value.data(), value.size());
    copy[value.size()] = '\0';
    return copy;
}

void freeFindingStrings(btrfs_guard_finding& finding) {
    std::free(const_cast<char*>(finding.code));
    std::free(const_cast<char*>(finding.stage));
    std::free(const_cast<char*>(finding.message));
    finding.code = nullptr;
    finding.stage = nullptr;
    finding.message = nullptr;
}

} // namespace

extern "C" int btrfs_guard_verify_file(const char* path,
                                        btrfs_guard_report* out) {
    if (path == nullptr || out == nullptr) {
        return -1;
    }
    *out = btrfs_guard_report{};

    try {
        const btrfs_guard::Report report = btrfs_guard::verifyFile(path);
        const std::size_t count = report.findings.size();

        btrfs_guard_finding* findings = nullptr;
        if (count != 0) {
            findings = new btrfs_guard_finding[count]{};
            for (std::size_t i = 0; i < count; ++i) {
                const btrfs_guard::Finding& source = report.findings[i];
                findings[i].code = duplicateString(source.code);
                findings[i].stage = duplicateString(source.stage);
                findings[i].message = duplicateString(source.message);
                findings[i].offset = source.offset;
                if (findings[i].code == nullptr ||
                    findings[i].stage == nullptr ||
                    findings[i].message == nullptr) {
                    for (std::size_t j = 0; j <= i; ++j) {
                        freeFindingStrings(findings[j]);
                    }
                    delete[] findings;
                    return -1;
                }
            }
        }

        out->accepted = report.accepted ? 1 : 0;
        out->image_bytes = report.stats.image_bytes;
        out->sectorsize = report.stats.sectorsize;
        out->nodesize = report.stats.nodesize;
        out->csum_type = report.stats.csum_type;
        out->finding_count = count;
        out->findings = findings;
        return 0;
    } catch (const std::exception&) {
        return -1;
    }
}

extern "C" void btrfs_guard_report_free(btrfs_guard_report* report) {
    if (report == nullptr) {
        return;
    }
    if (report->findings != nullptr) {
        for (std::size_t i = 0; i < report->finding_count; ++i) {
            freeFindingStrings(
                const_cast<btrfs_guard_finding&>(report->findings[i]));
        }
        delete[] const_cast<btrfs_guard_finding*>(report->findings);
    }
    *report = btrfs_guard_report{};
}
