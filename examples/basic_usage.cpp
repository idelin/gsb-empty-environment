// Minimal embedding example for the RFC 5280 Name Constraints library.
// Build via the project CMake target `ncv_example`, or directly:
//   clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
//       examples/basic_usage.cpp src/name_constraints.cpp -o ncv_example

#include <cstdio>
#include <string>
#include <vector>

#include "name_constraints/name_constraints.hpp"

using namespace ncv;

namespace {

NameConstraints build_root_constraints() {
    NameConstraints nc;
    nc.permitted.push_back(make_dns_subtree("example.com"));
    return nc;
}

NameConstraints build_intermediate_constraints() {
    NameConstraints nc;
    nc.permitted.push_back(make_dns_subtree("api.example.com"));
    nc.excluded.push_back(make_dns_subtree("admin.api.example.com"));
    nc.excluded.push_back(make_ipv4_subtree(
        {10, 0, 0, 0}, {255, 0, 0, 0}));
    return nc;
}

LeafCertificate make_leaf(std::vector<SanName> sans,
                          std::optional<std::string> cn = std::nullopt) {
    LeafCertificate leaf;
    leaf.san = std::move(sans);
    leaf.subject_cn = std::move(cn);
    return leaf;
}

int run_case(const ChainPolicy& policy,
             const std::string& label,
             const LeafCertificate& leaf,
             bool expect_ok) {
    ValidationReport report = policy.validate_leaf(leaf);
    std::printf("%-28s -> %s\n", label.c_str(),
                report.ok ? "ALLOW" : "DENY");
    if (!report.ok) {
        std::printf("%s", report.summary().c_str());
    }
    return report.ok == expect_ok ? 0 : 1;
}

} // namespace

int main() {
    ChainPolicy policy({build_root_constraints(),
                        build_intermediate_constraints()});

    int failures = 0;

    SanName good_dns;
    good_dns.kind = NameKind::Dns;
    good_dns.text = "service.api.example.com";
    failures += run_case(policy, "service.api.example.com",
                          make_leaf({good_dns}), true);

    SanName suffix_attack;
    suffix_attack.kind = NameKind::Dns;
    suffix_attack.text = "notexample.com";
    failures += run_case(policy, "notexample.com",
                          make_leaf({suffix_attack}), false);

    SanName wildcard_attack;
    wildcard_attack.kind = NameKind::Dns;
    wildcard_attack.text = "*.api.example.com";
    failures += run_case(policy, "*.api.example.com",
                          make_leaf({wildcard_attack}), false);

    SanName mapped_ip;
    mapped_ip.kind = NameKind::Ip;
    mapped_ip.ip = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                    0xFF, 0xFF, 10, 0, 0, 1}; // ::ffff:10.0.0.1
    failures += run_case(policy, "::ffff:10.0.0.1",
                          make_leaf({mapped_ip}), false);

    SanName fallback_ip;
    fallback_ip.kind = NameKind::Ip;
    fallback_ip.ip = Bytes{172, 16, 0, 1};
    LeafCertificate cn_fallback = make_leaf(
        {fallback_ip}, std::string("gateway.api.example.com"));
    failures += run_case(policy, "CN fallback gateway.api...",
                          cn_fallback, true);

    std::printf("\n%s\n", failures == 0
                             ? "all example cases behaved as expected"
                             : "some example cases failed");
    return failures == 0 ? 0 : 1;
}
