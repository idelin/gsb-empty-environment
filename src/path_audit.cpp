#include "aaudit/path_audit.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aaudit {
namespace {

void add_unique(std::vector<std::string>& values, std::string value) {
    if (std::find(values.begin(), values.end(), value) == values.end()) {
        values.push_back(std::move(value));
    }
}

std::string duplicate_slashes(std::string_view value) {
    std::string result;
    result.reserve(value.size() * 2U);
    for (char character : value) {
        result.push_back(character);
        if (character == '/') {
            result.push_back('/');
        }
    }
    return result;
}

std::string duplicate_inner_slashes(std::string_view value) {
    if (value.empty()) {
        return {};
    }
    std::string result;
    result.reserve(value.size() * 2U);
    const std::size_t begin = value.front() == '/' ? 1U : 0U;
    if (begin == 1U) {
        result.push_back('/');
    }
    for (std::size_t i = begin; i < value.size(); ++i) {
        result.push_back(value[i]);
        if (value[i] == '/') {
            result.push_back('/');
        }
    }
    return result;
}

std::string insert_dot_segment(std::string_view value) {
    const std::size_t slash = value.rfind('/');
    if (slash == std::string_view::npos) {
        return std::string(value) + "/.";
    }
    std::string result;
    result.reserve(value.size() + 2U);
    result.append(value.substr(0, slash + 1U));
    result.append("./");
    result.append(value.substr(slash + 1U));
    return result;
}

bool has_access(std::uint32_t access, std::uint32_t required) noexcept {
    return (access & required) == required;
}

void add_finding(AuditReport& report, std::string code, std::string path,
                 std::uint32_t state, std::uint32_t access,
                 std::string detail) {
    for (const Finding& existing : report.findings) {
        if (existing.code == code && existing.path == path &&
            existing.state == state && existing.access == access) {
            return;
        }
    }
    Finding finding;
    finding.code = std::move(code);
    finding.path = std::move(path);
    finding.state = state;
    finding.access = access;
    finding.detail = std::move(detail);
    report.findings.push_back(std::move(finding));
}

void audit_exact_match(const HfaMatcher& matcher, const std::string& path,
                       std::uint32_t forbidden,
                       const std::string& code, const std::string& detail,
                       AuditReport& report) {
    const PathMatch match = matcher.match(path);
    if ((match.access & forbidden) != 0U) {
        add_finding(report, code, path, match.state, match.access, detail);
    }
    const std::string normalized = normalize_path(path);
    if (!normalized.empty() && normalized != path) {
        const PathMatch normalized_match = matcher.match(normalized);
        if ((normalized_match.access & forbidden) != 0U) {
            add_finding(report, code, normalized, normalized_match.state,
                        normalized_match.access, detail);
        }
    }
}

void audit_reachable(const Hfa& hfa, const HfaMatcher& matcher,
                     const std::string& path, std::uint32_t required_access,
                     const std::string& code, const std::string& detail,
                     AuditReport& report) {
    const PathMatch prefix = matcher.match(path);
    if (prefix.state == 0U && path != "/" && !path.empty()) {
        return;
    }
    const std::vector<std::uint32_t> states =
        reachable_states(hfa, prefix.state);
    for (std::uint32_t state : states) {
        const std::uint32_t access = hfa.permissions(state);
        if (has_access(access, required_access)) {
            add_finding(report, code, path, state, access, detail);
            break;
        }
    }
}

bool name_mentions_hfa(std::string_view name) {
    std::string lowered;
    lowered.reserve(name.size());
    for (char character : name) {
        lowered.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(character))));
    }
    return lowered.find("hfa") != std::string::npos ||
           lowered.find("dfa") != std::string::npos;
}

bool has_yyth_magic(ByteView blob, Endian endian) noexcept {
    return blob.size() >= sizeof(std::uint32_t) &&
           read_u32(blob, 0, endian) == kYythMagic;
}

}  // namespace

PathMatch HfaMatcher::match(ByteView path) const noexcept {
    std::uint32_t state = 0;
    for (std::size_t i = 0; i < path.size(); ++i) {
        state = hfa_.transition(state, path[i]);
    }
    const std::uint32_t access = hfa_.permissions(state);
    return PathMatch{state, access, access != 0U};
}

std::string normalize_path(std::string_view path) {
    const std::size_t nul = path.find('\0');
    if (nul != std::string_view::npos) {
        path = path.substr(0, nul);
    }
    if (path.empty()) {
        return {};
    }

    const bool absolute = path.front() == '/';
    std::vector<std::string_view> components;
    std::size_t position = 0;
    while (position < path.size()) {
        while (position < path.size() && path[position] == '/') {
            ++position;
        }
        const std::size_t begin = position;
        while (position < path.size() && path[position] != '/') {
            ++position;
        }
        const std::string_view component = path.substr(begin, position - begin);
        if (component.empty() || component == ".") {
            continue;
        }
        if (component == "..") {
            if (!components.empty() && components.back() != "..") {
                components.pop_back();
            } else if (!absolute) {
                components.push_back(component);
            }
            continue;
        }
        components.push_back(component);
    }

    std::string result;
    if (absolute) {
        result.push_back('/');
    }
    for (std::size_t i = 0; i < components.size(); ++i) {
        if (i != 0U) {
            result.push_back('/');
        }
        result.append(components[i].data(), components[i].size());
    }
    if (result.empty()) {
        return absolute ? "/" : "";
    }
    return result;
}

std::vector<std::string> path_variants(std::string_view base_path) {
    std::vector<std::string> variants;
    const std::string base(base_path);
    add_unique(variants, base);
    add_unique(variants, base + "/");
    add_unique(variants, duplicate_slashes(base));
    add_unique(variants, duplicate_inner_slashes(base));
    add_unique(variants, insert_dot_segment(base));
    add_unique(variants, base + "/.");

    std::string nul_variant = base;
    nul_variant.push_back('\0');
    add_unique(variants, nul_variant);
    add_unique(variants, nul_variant + "/evil");
    add_unique(variants, base + "/\0evil");
    if (!base.empty() && base.front() == '/') {
        add_unique(variants, "/" + base);
    } else {
        add_unique(variants, "//" + base);
    }

    const std::string normalized = normalize_path(base);
    if (!normalized.empty() && normalized != base) {
        add_unique(variants, normalized);
        add_unique(variants, normalized + "/");
        add_unique(variants, duplicate_slashes(normalized));
        add_unique(variants, insert_dot_segment(normalized));
    }
    return variants;
}

std::vector<std::uint32_t> reachable_states(const Hfa& hfa,
                                            std::uint32_t start_state) {
    std::vector<std::uint32_t> result;
    if (start_state >= hfa.num_states) {
        return result;
    }

    std::vector<std::uint8_t> visited(hfa.num_states, 0U);
    std::deque<std::uint32_t> queue;
    visited[start_state] = 1U;
    queue.push_back(start_state);
    while (!queue.empty()) {
        const std::uint32_t state = queue.front();
        queue.pop_front();
        result.push_back(state);
        for (std::size_t byte = 0; byte < 256U; ++byte) {
            const std::uint8_t byte_value = static_cast<std::uint8_t>(byte);
            const bool explicit_transition =
                hfa.has_explicit_transition(state, byte_value);
            const std::uint32_t next = hfa.transition(state, byte_value);
            if (next < hfa.num_states && visited[next] == 0U &&
                (next != 0U || state == 0U || explicit_transition)) {
                visited[next] = 1U;
                queue.push_back(next);
            }
        }
    }
    return result;
}

AuditPolicy default_security_baseline() {
    AuditPolicy policy;
    policy.sensitive_paths.push_back(
        SensitivePath{"/etc/shadow", false, AA_MAY_WRITE | AA_EXEC_UX});
    policy.sensitive_paths.push_back(
        SensitivePath{"/proc/sys/kernel", true, AA_MAY_WRITE | AA_EXEC_UX});
    policy.sensitive_paths.push_back(
        SensitivePath{"/dev/mem", false, AA_MAY_WRITE | AA_EXEC_UX});
    policy.writable_exec_dirs.push_back(
        WritableExecutableDir{"/tmp", AA_MAY_WRITE | AA_MAY_EXEC, true});
    policy.writable_exec_dirs.push_back(
        WritableExecutableDir{"/dev/shm", AA_MAY_WRITE | AA_MAY_EXEC, true});
    return policy;
}

void AuditReport::merge(const AuditReport& other) {
    for (const Finding& finding : other.findings) {
        findings.push_back(finding);
    }
}

AuditReport audit_hfa(const Hfa& hfa, const AuditPolicy& policy) {
    AuditReport report;
    const HfaMatcher matcher(hfa);

    for (const SensitivePath& sensitive : policy.sensitive_paths) {
        const std::uint32_t forbidden = sensitive.forbidden_access;
        const auto add_checks = [&](const std::string& variant) {
            if ((forbidden & AA_MAY_WRITE) != 0U) {
                audit_exact_match(matcher, variant, AA_MAY_WRITE,
                                  "sensitive_path.write",
                                  "sensitive path receives write access",
                                  report);
            }
            if ((forbidden & AA_EXEC_UX) != 0U) {
                audit_exact_match(matcher, variant, AA_EXEC_UX,
                                  "sensitive_path.ux",
                                  "sensitive path receives unconfined execute",
                                  report);
            }
            const bool canonical_variant = normalize_path(variant) == variant;
            if (sensitive.recursive && canonical_variant) {
                const std::string descendant_prefix =
                    (!variant.empty() && variant.back() == '/')
                        ? variant
                        : variant + "/";
                if ((forbidden & AA_MAY_WRITE) != 0U) {
                    audit_reachable(hfa, matcher, descendant_prefix,
                                    AA_MAY_WRITE,
                                    "sensitive_path.recursive_write",
                                    "a reachable descendant receives write access",
                                    report);
                }
                if ((forbidden & AA_EXEC_UX) != 0U) {
                    audit_reachable(hfa, matcher, descendant_prefix,
                                    AA_EXEC_UX,
                                    "sensitive_path.recursive_ux",
                                    "a reachable descendant receives unconfined execute",
                                    report);
                }
            }
        };

        for (const std::string& variant : path_variants(sensitive.path)) {
            add_checks(variant);
        }

        std::string nul_prefix = sensitive.path;
        nul_prefix.push_back('\0');
        if ((forbidden & AA_MAY_WRITE) != 0U) {
            audit_reachable(hfa, matcher, nul_prefix, AA_MAY_WRITE,
                            "sensitive_path.nul_write",
                            "data after an embedded NUL reaches write access",
                            report);
        }
        if ((forbidden & AA_EXEC_UX) != 0U) {
            audit_reachable(hfa, matcher, nul_prefix, AA_EXEC_UX,
                            "sensitive_path.nul_ux",
                            "data after an embedded NUL reaches unconfined execute",
                            report);
        }
    }

    for (const WritableExecutableDir& directory : policy.writable_exec_dirs) {
        const auto add_checks = [&](const std::string& variant) {
            const PathMatch exact = matcher.match(variant);
            if (has_access(exact.access, directory.writable_exec_mask)) {
                add_finding(report, "writable_dir.write_exec", variant,
                            exact.state, exact.access,
                            "writable path simultaneously receives write and execute");
            }
            if (directory.forbid_unconfined_exec &&
                (exact.access & AA_EXEC_UX) != 0U) {
                add_finding(report, "writable_dir.ux", variant, exact.state,
                            exact.access,
                            "writable path receives unconfined execute");
            }

            if (normalize_path(variant) == variant) {
                const std::string descendant_prefix =
                    (!variant.empty() && variant.back() == '/')
                        ? variant
                        : variant + "/";
                audit_reachable(hfa, matcher, descendant_prefix,
                                directory.writable_exec_mask,
                                "writable_dir.reachable_write_exec",
                                "a reachable writable descendant receives write and execute",
                                report);
                if (directory.forbid_unconfined_exec) {
                    audit_reachable(hfa, matcher, descendant_prefix,
                                    AA_EXEC_UX,
                                    "writable_dir.reachable_ux",
                                    "a reachable writable descendant receives unconfined execute",
                                    report);
                }
            }
        };

        for (const std::string& variant : path_variants(directory.path)) {
            add_checks(variant);
        }

        std::string nul_prefix = directory.path;
        nul_prefix.push_back('\0');
        audit_reachable(hfa, matcher, nul_prefix,
                        directory.writable_exec_mask,
                        "writable_dir.nul_write_exec",
                        "data after an embedded NUL reaches write and execute",
                        report);
        if (directory.forbid_unconfined_exec) {
            audit_reachable(hfa, matcher, nul_prefix, AA_EXEC_UX,
                            "writable_dir.nul_ux",
                            "data after an embedded NUL reaches unconfined execute",
                            report);
        }
    }

    return report;
}

AuditReport audit_hfa(const Hfa& hfa) {
    return audit_hfa(hfa, default_security_baseline());
}

Status audit_profile(ByteView input, const ProfileAuditOptions& options,
                     ProfileAuditReport& report) {
    report = ProfileAuditReport{};
    const Status unpack_status =
        unpack(input, options.unpack_options, report.document);
    if (!unpack_status.ok()) {
        return unpack_status;
    }

    bool found_candidate = false;
    for (const UnpackedValue* blob_value : collect_blobs(report.document)) {
        const ByteView blob(blob_value->blob);
        const bool magic_big = has_yyth_magic(blob, Endian::Big);
        const bool magic_little = has_yyth_magic(blob, Endian::Little);
        if (!magic_big && !magic_little &&
            !name_mentions_hfa(blob_value->name)) {
            continue;
        }
        found_candidate = true;

        HfaParseOptions parse_options = options.hfa_parse_options;
        if (magic_little && !magic_big) {
            parse_options.endian = Endian::Little;
        }
        Hfa hfa;
        const Status hfa_status =
            parse_hfa(blob, parse_options, options.hfa_validation_options, hfa);
        if (!hfa_status.ok()) {
            return hfa_status;
        }
        report.hfas.push_back(std::move(hfa));
    }

    if (!found_candidate || report.hfas.empty()) {
        return Status::failure(ErrorCode::NoHfaBlob, 0,
                               "binary profile does not contain a yyth HFA blob");
    }

    for (const Hfa& hfa : report.hfas) {
        report.audit.merge(audit_hfa(hfa, options.policy));
    }
    if (!report.audit.ok()) {
        return Status::failure(
            ErrorCode::AuditViolation, 0,
            "profile contains " +
                std::to_string(report.audit.findings.size()) +
                " policy safety finding(s)");
    }
    return Status::success();
}

}  // namespace aaudit
