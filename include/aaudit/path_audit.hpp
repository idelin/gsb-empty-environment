#ifndef AAUDIT_PATH_AUDIT_HPP
#define AAUDIT_PATH_AUDIT_HPP

#include "aaudit/hfa.hpp"
#include "aaudit/unpack.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace aaudit {

struct PathMatch {
    std::uint32_t state = 0;
    std::uint32_t access = 0;
    bool accepted = false;
};

class HfaMatcher {
public:
    explicit HfaMatcher(const Hfa& hfa) : hfa_(hfa) {}

    PathMatch match(ByteView path) const noexcept;
    PathMatch match(std::string_view path) const noexcept {
        return match(ByteView(path));
    }

private:
    const Hfa& hfa_;
};

std::string normalize_path(std::string_view path);
std::vector<std::string> path_variants(std::string_view base_path);
std::vector<std::uint32_t> reachable_states(const Hfa& hfa,
                                            std::uint32_t start_state);

struct SensitivePath {
    std::string path;
    bool recursive = false;
    std::uint32_t forbidden_access = AA_MAY_WRITE | AA_EXEC_UX;
};

struct WritableExecutableDir {
    std::string path;
    std::uint32_t writable_exec_mask = AA_MAY_WRITE | AA_MAY_EXEC;
    bool forbid_unconfined_exec = true;
};

struct AuditPolicy {
    std::vector<SensitivePath> sensitive_paths;
    std::vector<WritableExecutableDir> writable_exec_dirs;
};

AuditPolicy default_security_baseline();

struct Finding {
    std::string code;
    std::string path;
    std::string detail;
    std::uint32_t state = 0;
    std::uint32_t access = 0;
};

struct AuditReport {
    std::vector<Finding> findings;

    bool ok() const noexcept { return findings.empty(); }
    void merge(const AuditReport& other);
};

AuditReport audit_hfa(const Hfa& hfa, const AuditPolicy& policy);
AuditReport audit_hfa(const Hfa& hfa);

struct ProfileAuditOptions {
    UnpackOptions unpack_options;
    HfaParseOptions hfa_parse_options;
    HfaValidationOptions hfa_validation_options;
    AuditPolicy policy = default_security_baseline();
};

struct ProfileAuditReport {
    UnpackedDocument document;
    std::vector<Hfa> hfas;
    AuditReport audit;

    bool ok() const noexcept { return audit.ok(); }
};

Status audit_profile(ByteView input, const ProfileAuditOptions& options,
                     ProfileAuditReport& report);

}  // namespace aaudit

#endif
