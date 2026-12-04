// C ABI wrapper around the C++ audit API.

#include "hdf5_audit/hdf5_audit_c.h"
#include "hdf5_audit/hdf5_audit.hpp"

#include <cstdlib>
#include <cstring>
#include <string>

namespace {

char* duplicateToMalloc(const std::string& text) {
    char* copy = static_cast<char*>(std::malloc(text.size() + 1));
    if (copy == nullptr) {
        return nullptr;
    }
    std::memcpy(copy, text.data(), text.size());
    copy[text.size()] = '\0';
    return copy;
}

}  // namespace

extern "C" char* hdf5_audit_scan_file(const char* path) {
    if (path == nullptr) {
        return nullptr;
    }
    hdf5audit::AuditReport report = hdf5audit::auditFile(std::string(path));
    return duplicateToMalloc(report.toJson());
}

extern "C" int hdf5_audit_accepted_file(const char* path) {
    if (path == nullptr) {
        return -1;
    }
    hdf5audit::AuditReport report = hdf5audit::auditFile(std::string(path));
    return report.accepted ? 1 : 0;
}

extern "C" void hdf5_audit_free(void* pointer) {
    std::free(pointer);
}

extern "C" const char* hdf5_audit_version(void) {
    return "1.0.0";
}
