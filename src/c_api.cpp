// C ABI wrapper around the C++17 audit engine.

#include "somgate/som_gate_c.h"
#include "somgate/som_gate.hpp"

#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <string>

struct somgate_report {
    somgate::AuditReport report;
};

namespace {

char* dup_string(const std::string& value) {
    char* copy = static_cast<char*>(std::malloc(value.size() + 1));
    if (copy == nullptr) {
        return nullptr;
    }
    std::memcpy(copy, value.data(), value.size());
    copy[value.size()] = '\0';
    return copy;
}

} // namespace

extern "C" somgate_report_t* somgate_audit_memory(const uint8_t* data,
                                                  size_t size) {
    try {
        auto handle = std::make_unique<somgate_report_t>();
        handle->report = somgate::audit_memory(data, size);
        return handle.release();
    } catch (const std::bad_alloc&) {
        return nullptr;
    } catch (...) {
        return nullptr;
    }
}

extern "C" somgate_report_t* somgate_audit_file(const char* path) {
    if (path == nullptr) {
        return nullptr;
    }
    try {
        auto handle = std::make_unique<somgate_report_t>();
        handle->report = somgate::audit_file(std::string(path));
        return handle.release();
    } catch (const std::bad_alloc&) {
        return nullptr;
    } catch (...) {
        return nullptr;
    }
}

extern "C" somgate_verdict_t somgate_report_verdict(
    const somgate_report_t* report) {
    if (report == nullptr) {
        return SOMGATE_ERROR;
    }
    switch (report->report.verdict) {
        case somgate::Verdict::Accept: return SOMGATE_ACCEPT;
        case somgate::Verdict::Reject:  return SOMGATE_REJECT;
        case somgate::Verdict::Error:  return SOMGATE_ERROR;
    }
    return SOMGATE_ERROR;
}

extern "C" char* somgate_report_json(const somgate_report_t* report) {
    if (report == nullptr) {
        return nullptr;
    }
    return dup_string(report->report.to_json_compact());
}

extern "C" int somgate_report_finding_count(const somgate_report_t* report) {
    if (report == nullptr) {
        return 0;
    }
    return static_cast<int>(report->report.findings.size());
}

extern "C" const char* somgate_report_code(const somgate_report_t* report,
                                            int index) {
    if (report == nullptr || index < 0 ||
        static_cast<std::size_t>(index) >= report->report.findings.size()) {
        return nullptr;
    }
    return report->report.findings[static_cast<std::size_t>(index)].code.c_str();
}

extern "C" void somgate_free_string(char* string) {
    std::free(string);
}

extern "C" void somgate_report_free(somgate_report_t* report) {
    delete report;
}

extern "C" const char* somgate_version(void) {
    return somgate::version_string();
}
