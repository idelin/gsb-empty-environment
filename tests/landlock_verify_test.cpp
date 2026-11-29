#include "landlock_verify/landlock_verify.hpp"

#include <cstddef>
#include <iostream>
#include <string>
#include <vector>

namespace lv = landlock_verify;

namespace {

int failures = 0;

void expect(bool condition, const std::string& message)
{
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

bool subset(lv::FsMask lhs, lv::FsMask rhs)
{
    return (lhs & static_cast<lv::FsMask>(~rhs)) == 0U;
}

bool has_denial(const lv::AccessDecision& decision, lv::DenialReason reason)
{
    for (const lv::Denial& denial : decision.denials) {
        if (denial.reason == reason) {
            return true;
        }
    }
    return false;
}

lv::PolicyLayer layer(lv::FsMask handled, std::vector<lv::PathBeneathRule> rules)
{
    lv::PolicyLayer result;
    result.abi_version = 5U;
    result.handled_access_fs = handled;
    result.rules = std::move(rules);
    return result;
}

void test_multilayer_monotonic_convergence()
{
    lv::VirtualFileSystem vfs;
    const lv::NodeId sandbox = vfs.add_directory_path("/sandbox");
    vfs.add_directory_path("/sandbox/sub");
    vfs.add_file_path("/sandbox/sub/file");

    const lv::FsMask base = lv::mask_of(
        {lv::FsAccess::ReadFile, lv::FsAccess::WriteFile, lv::FsAccess::ReadDir});
    lv::Policy policy;
    policy.layers.push_back(
        layer(lv::kAllFsAccess, {lv::PathBeneathRule{sandbox, base}}));
    policy.layers.push_back(
        layer(lv::kAllFsAccess,
              {lv::PathBeneathRule{
                  sandbox, lv::mask_of({lv::FsAccess::ReadFile, lv::FsAccess::ReadDir})}}));

    const lv::PolicyVerifier verifier(policy, vfs);
    expect(verifier.validation().ok(), "multilayer policy should validate");

    const lv::ResolvedPath path = vfs.resolve("/sandbox/sub/file");
    expect(path.ok(), "path must resolve");

    const lv::AccessDecision read =
        verifier.check_resolved(path, lv::bit(lv::FsAccess::ReadFile));
    const lv::AccessDecision write =
        verifier.check_resolved(path, lv::bit(lv::FsAccess::WriteFile));
    expect(read.allowed, "READ_FILE survives intersection");
    expect(!write.allowed, "WRITE_FILE is removed by the inner layer");

    const std::vector<lv::ConvergenceStep> trace =
        verifier.convergence_trace(path, lv::kAllFsAccess);
    expect(trace.size() == 2U, "one convergence step per layer");
    lv::FsMask previous = lv::kAllFsAccess;
    for (const lv::ConvergenceStep& step : trace) {
        expect(subset(step.allowed_access, previous),
               "each layer intersection must be monotone");
        previous = step.allowed_access;
    }
    expect(previous == verifier.effective_access(path, lv::kAllFsAccess),
           "trace must end at the effective mask");
    expect(!lv::has(previous, lv::FsAccess::WriteFile),
           "effective mask must not regain WRITE_FILE");
}

void test_legal_subtree_and_unhandled_semantics()
{
    lv::VirtualFileSystem vfs;
    const lv::NodeId sandbox = vfs.add_directory_path("/sandbox");
    const lv::NodeId sub = vfs.add_directory_path("/sandbox/sub");
    vfs.add_file_path("/sandbox/file");
    vfs.add_file_path("/sandbox/sub/file");
    vfs.add_file_path("/outside/file");

    lv::Policy policy;
    policy.layers.push_back(layer(
        lv::kAllFsAccess,
        {lv::PathBeneathRule{
            sandbox,
            lv::mask_of({lv::FsAccess::ReadFile, lv::FsAccess::WriteFile,
                         lv::FsAccess::ReadDir})}}));
    const lv::PolicyVerifier verifier(policy, vfs);

    expect(verifier.check_path("/sandbox/file", lv::bit(lv::FsAccess::ReadFile)).allowed,
           "authorized subtree read must be allowed");
    expect(verifier.check_path("/sandbox/file", lv::bit(lv::FsAccess::WriteFile)).allowed,
           "authorized subtree write must be allowed");
    expect(!verifier.check_path("/sandbox/file", lv::bit(lv::FsAccess::Execute)).allowed,
           "handled but ungranted EXECUTE must be denied");
    expect(!verifier.check_path("/outside/file", lv::bit(lv::FsAccess::ReadFile)).allowed,
           "path outside every rule must be denied for handled rights");

    lv::Policy readonly_policy;
    readonly_policy.layers.push_back(layer(
        lv::bit(lv::FsAccess::ReadFile),
        {lv::PathBeneathRule{sandbox, lv::bit(lv::FsAccess::ReadFile)}}));
    const lv::PolicyVerifier readonly_verifier(readonly_policy, vfs);
    expect(readonly_verifier
               .check_path("/outside/file", lv::bit(lv::FsAccess::WriteFile))
               .allowed,
           "an unhandled permission must remain unrestricted");

    lv::Policy union_policy;
    union_policy.layers.push_back(layer(
        lv::mask_of(
            {lv::FsAccess::ReadFile, lv::FsAccess::WriteFile, lv::FsAccess::ReadDir}),
        {lv::beneath(
             sandbox,
             lv::mask_of({lv::FsAccess::ReadFile, lv::FsAccess::ReadDir})),
         lv::beneath(sub, lv::bit(lv::FsAccess::WriteFile))}));
    const lv::PolicyVerifier union_verifier(union_policy, vfs);
    const lv::FsMask combined = lv::mask_of(
        {lv::FsAccess::ReadFile, lv::FsAccess::WriteFile});
    expect(union_verifier.check_path("/sandbox/sub/file", combined).allowed,
           "multiple matching ancestor rules must be unioned within a layer");
}

void test_rename_and_link_refer_escalation()
{
    lv::VirtualFileSystem vfs;
    const lv::NodeId restricted = vfs.add_directory_path("/sandbox/restricted");
    const lv::NodeId public_dir = vfs.add_directory_path("/sandbox/public");
    vfs.add_file_path("/sandbox/restricted/file");

    const lv::FsMask restricted_rights = lv::mask_of(
        {lv::FsAccess::ReadFile, lv::FsAccess::ReadDir, lv::FsAccess::Refer,
         lv::FsAccess::RemoveFile, lv::FsAccess::MakeReg});
    const lv::FsMask public_rights = lv::mask_of(
        {lv::FsAccess::ReadFile, lv::FsAccess::ReadDir, lv::FsAccess::WriteFile,
         lv::FsAccess::Refer, lv::FsAccess::RemoveFile, lv::FsAccess::MakeReg});

    lv::Policy policy;
    policy.layers.push_back(layer(
        lv::kAllFsAccess,
        {lv::PathBeneathRule{restricted, restricted_rights},
         lv::PathBeneathRule{public_dir, public_rights}}));
    const lv::PolicyVerifier verifier(policy, vfs);

    const lv::AccessDecision rename =
        verifier.check_rename("/sandbox/restricted/file", "/sandbox/public", false);
    expect(!rename.allowed, "rename into a broader directory must be denied");
    expect(has_denial(rename, lv::DenialReason::PermissionEscalation),
           "rename denial must identify permission escalation");

    const lv::AccessDecision link =
        verifier.check_link("/sandbox/restricted/file", "/sandbox/public");
    expect(!link.allowed, "hard link into a broader directory must be denied");
    expect(has_denial(link, lv::DenialReason::PermissionEscalation),
           "link denial must identify permission escalation");

    const lv::AccessDecision directory_link =
        verifier.check_link("/sandbox/restricted", "/sandbox/public");
    expect(!directory_link.allowed
               && has_denial(directory_link, lv::DenialReason::InvalidRequest),
           "hard links to directories must be rejected");

    const lv::AccessDecision same_directory =
        verifier.check_rename("/sandbox/restricted/file", "/sandbox/restricted", false);
    expect(same_directory.allowed,
           "same-directory rename must not require REFER or gain rights");

    const lv::AuditReport report = verifier.audit();
    expect(report.has_code(lv::FindingCode::RenameEscalation),
           "static audit must find the rename escalation");
}

void test_bind_mount_escape()
{
    lv::VirtualFileSystem vfs;
    const lv::NodeId sandbox = vfs.add_directory_path("/sandbox");
    vfs.add_directory_path("/sandbox/host");
    vfs.add_directory_path("/sandbox/data");
    vfs.add_directory_path("/sandbox/data2");
    vfs.add_directory_path("/etc");
    vfs.add_file_path("/etc/shadow");
    vfs.add_file_path("/sandbox/data/inside");
    vfs.add_bind_mount_path("/sandbox/host", "/etc");
    vfs.add_bind_mount_path("/sandbox/data2", "/sandbox/data");

    lv::Policy policy;
    policy.layers.push_back(
        layer(lv::kAllFsAccess, {lv::PathBeneathRule{sandbox, lv::kAllFsAccess}}));
    const lv::PolicyVerifier verifier(policy, vfs);

    const lv::AccessDecision escaped =
        verifier.check_path("/sandbox/host/shadow", lv::bit(lv::FsAccess::ReadFile));
    expect(!escaped.allowed,
           "bind mount must not inherit authorization from the namespace mountpoint");

    expect(verifier.check_path("/sandbox/data/inside", lv::bit(lv::FsAccess::ReadFile)).allowed,
           "ordinary authorized subtree remains readable");
    expect(verifier.check_path("/sandbox/data2/inside", lv::bit(lv::FsAccess::ReadFile)).allowed,
           "bind mount whose source and mountpoint share an authorization anchor is allowed");

    const lv::AuditReport report = verifier.audit();
    expect(report.has_code(lv::FindingCode::BindMountEscape),
           "static audit must flag a bind mount backed by an external path");
}

void test_symlink_escape()
{
    lv::VirtualFileSystem vfs;
    const lv::NodeId sandbox = vfs.add_directory_path("/sandbox");
    vfs.add_directory_path("/etc");
    vfs.add_file_path("/etc/shadow");
    vfs.add_symlink_path("/sandbox/escape", "/etc/shadow");

    lv::Policy policy;
    policy.layers.push_back(layer(
        lv::kAllFsAccess,
        {lv::PathBeneathRule{sandbox, lv::bit(lv::FsAccess::ReadFile)}}));
    const lv::PolicyVerifier verifier(policy, vfs);

    const lv::AccessDecision escaped =
        verifier.check_path("/sandbox/escape", lv::bit(lv::FsAccess::ReadFile));
    expect(!escaped.allowed, "symlink must be evaluated at its resolved target");

    const lv::AuditReport report = verifier.audit();
    expect(report.has_code(lv::FindingCode::SymlinkEscape),
           "static audit must flag the sensitive symlink target");
}

void test_direct_sensitive_path_reachability()
{
    lv::VirtualFileSystem vfs;
    vfs.add_file_path("/etc/shadow");

    lv::Policy policy;
    policy.layers.push_back(layer(
        lv::kAllFsAccess,
        {lv::beneath(vfs.root(), lv::bit(lv::FsAccess::ReadFile))}));
    const lv::PolicyVerifier verifier(policy, vfs);

    expect(verifier.check_path("/etc/shadow", lv::bit(lv::FsAccess::ReadFile)).allowed,
           "root rule grants the requested read in the model");
    expect(verifier.audit().has_code(lv::FindingCode::SensitivePathReachable),
           "audit must flag explicit access to a sensitive host path");
}

void test_dangling_sensitive_symlink_audit()
{
    lv::VirtualFileSystem vfs;
    const lv::NodeId sandbox = vfs.add_directory_path("/sandbox");
    vfs.add_symlink_path("/sandbox/dangling", "/proc/self/mem");

    lv::Policy policy;
    policy.layers.push_back(layer(
        lv::kAllFsAccess,
        {lv::beneath(sandbox, lv::bit(lv::FsAccess::ReadFile))}));
    const lv::PolicyVerifier verifier(policy, vfs);

    expect(!verifier.check_path("/sandbox/dangling", lv::bit(lv::FsAccess::ReadFile)).allowed,
           "dangling sensitive symlink must fail closed at runtime");
    expect(verifier.audit().has_code(lv::FindingCode::SymlinkEscape),
           "audit must detect a dangling symlink aimed at a sensitive path");
}

void test_abi_downgrade_truncate_and_ioctl()
{
    lv::VirtualFileSystem vfs;
    const lv::NodeId sandbox = vfs.add_directory_path("/sandbox");
    vfs.add_file_path("/sandbox/file");

    lv::PolicyLayer abi2;
    abi2.abi_version = 2U;
    abi2.handled_access_fs = lv::AbiTraits::fs_access_mask(2U);
    abi2.rules.push_back(
        lv::PathBeneathRule{sandbox, lv::AbiTraits::fs_access_mask(2U)});

    lv::Policy policy;
    policy.layers.push_back(abi2);
    const lv::PolicyVerifier verifier(policy, vfs);
    expect(verifier.validation().ok(), "valid ABI-2 mask must validate");

    expect(verifier.check_path("/sandbox/file", lv::bit(lv::FsAccess::Truncate)).allowed,
           "ABI-2 TRUNCATE omission must reproduce default-allow semantics");
    expect(verifier.check_path("/sandbox/file", lv::bit(lv::FsAccess::IoctlDev)).allowed,
           "ABI-2 IOCTL_DEV omission must reproduce default-allow semantics");

    const lv::AuditReport report = verifier.audit();
    expect(report.has_code(lv::FindingCode::AbiMissingTruncate),
           "audit must report the ABI TRUNCATE gap");
    expect(report.has_code(lv::FindingCode::AbiMissingIoctlDev),
           "audit must report the ABI IOCTL_DEV gap");
}

void test_allowed_access_validation()
{
    lv::VirtualFileSystem vfs;
    const lv::NodeId sandbox = vfs.add_directory_path("/sandbox");

    lv::Policy policy;
    policy.layers.push_back(layer(
        lv::bit(lv::FsAccess::ReadFile),
        {lv::PathBeneathRule{
            sandbox, lv::mask_of({lv::FsAccess::ReadFile, lv::FsAccess::Refer})}}));

    const lv::PolicyVerifier verifier(policy, vfs);
    expect(!verifier.validation().ok(), "allowed_access outside handled bits must fail");
    expect(verifier.validation().has_code(lv::DiagnosticCode::RuleOutsideHandledAccess),
           "validation must report RuleOutsideHandledAccess");
    expect(!verifier.check_path("/sandbox", lv::bit(lv::FsAccess::ReadFile)).allowed,
           "invalid policy must fail closed");

    lv::Policy abi_policy;
    lv::PolicyLayer abi1;
    abi1.abi_version = 1U;
    abi1.handled_access_fs = lv::bit(lv::FsAccess::Refer);
    abi1.rules.push_back(lv::PathBeneathRule{sandbox, lv::bit(lv::FsAccess::Refer)});
    abi_policy.layers.push_back(abi1);
    const lv::PolicyVerifier abi_verifier(abi_policy, vfs);
    expect(abi_verifier.validation().has_code(lv::DiagnosticCode::UnsupportedFsAccess),
           "ABI v1 must reject REFER in handled_access_fs");
}

void test_nested_handled_omission()
{
    lv::VirtualFileSystem vfs;
    const lv::NodeId sandbox = vfs.add_directory_path("/sandbox");
    vfs.add_file_path("/sandbox/file");

    lv::Policy policy;
    policy.layers.push_back(layer(
        lv::mask_of({lv::FsAccess::ReadFile, lv::FsAccess::WriteFile}),
        {lv::PathBeneathRule{
            sandbox,
            lv::mask_of({lv::FsAccess::ReadFile, lv::FsAccess::WriteFile})}}));
    policy.layers.push_back(layer(
        lv::bit(lv::FsAccess::ReadFile),
        {lv::PathBeneathRule{sandbox, lv::bit(lv::FsAccess::ReadFile)}}));

    const lv::PolicyVerifier verifier(policy, vfs);
    expect(verifier.validation().ok(), "per-layer subset masks must validate");
    expect(verifier.check_path("/sandbox/file", lv::bit(lv::FsAccess::WriteFile)).allowed,
           "the inner layer's omitted bit must behave as unrestricted");

    const lv::AuditReport report = verifier.audit();
    expect(report.has_code(lv::FindingCode::HandledBitOmission),
           "audit must report inconsistent handled_access_fs bits");
    expect(!report.safe(), "a critical handled-bit omission is unsafe");
}

void test_overlay_boundary()
{
    lv::VirtualFileSystem vfs;
    const lv::NodeId sandbox = vfs.add_directory_path("/sandbox");
    vfs.add_directory_path("/upper");
    vfs.add_directory_path("/lower");
    vfs.add_file_path("/upper/file");
    vfs.add_overlay_mount_path("/sandbox/view", "/upper", "/lower");

    lv::Policy policy;
    policy.layers.push_back(layer(
        lv::kAllFsAccess,
        {lv::PathBeneathRule{sandbox, lv::bit(lv::FsAccess::ReadFile)}}));
    const lv::PolicyVerifier verifier(policy, vfs);

    const lv::ResolvedPath path = vfs.resolve("/sandbox/view/file");
    expect(path.ok(), "overlay path must resolve through the upper layer");
    expect(!verifier.check_resolved(path, lv::bit(lv::FsAccess::ReadFile)).allowed,
           "an external overlay backing path must not inherit mountpoint authorization");
    expect(verifier.audit().has_code(lv::FindingCode::OverlayEscape),
           "audit must report the overlay escape");
}

void test_path_cleanup_and_symlink_relative_resolution()
{
    lv::VirtualFileSystem vfs;
    vfs.add_directory_path("/sandbox/dir");
    vfs.add_file_path("/sandbox/dir/file");
    vfs.add_symlink_path("/sandbox/relative", "dir/file");

    const lv::ResolvedPath dotted = vfs.resolve("/sandbox/dir/../dir/file");
    expect(dotted.ok(), "dot-dot traversal must resolve");
    expect(dotted.logical_path() == "/sandbox/dir/file",
           "logical path must be normalized by traversal");

    const lv::ResolvedPath relative = vfs.resolve("/sandbox/relative");
    expect(relative.ok(), "relative symlink target must resolve");
    expect(relative.logical_path() == "/sandbox/dir/file",
           "relative symlink must resolve from the symlink parent");

    const lv::ResolvedPath missing = vfs.resolve("/sandbox/missing");
    expect(!missing.ok(), "missing path must fail resolution");

    const lv::ResolvedPath file_with_slash = vfs.resolve("/sandbox/dir/file/");
    expect(!file_with_slash.ok(), "trailing slash on a file must fail resolution");
}

void test_layer_limit_and_network()
{
    lv::VirtualFileSystem vfs;
    const lv::NodeId sandbox = vfs.add_directory_path("/sandbox");

    lv::Policy sixteen;
    for (int index = 0; index < 16; ++index) {
        sixteen.layers.push_back(lv::make_layer(
            5U,
            lv::bit(lv::FsAccess::ReadFile),
            {lv::beneath(sandbox, lv::bit(lv::FsAccess::ReadFile))}));
    }
    const lv::PolicyVerifier max_layers(sixteen, vfs);
    expect(max_layers.validation().ok(), "exactly 16 nested layers must be accepted");

    lv::Policy seventeen;
    for (int index = 0; index < 17; ++index) {
        seventeen.layers.push_back(layer(
            lv::bit(lv::FsAccess::ReadFile),
            {lv::PathBeneathRule{sandbox, lv::bit(lv::FsAccess::ReadFile)}}));
    }
    const lv::PolicyVerifier too_many(seventeen, vfs);
    expect(too_many.validation().has_code(lv::DiagnosticCode::TooManyLayers),
           "more than 16 nested layers must be rejected");

    lv::PolicyLayer net_layer;
    net_layer.abi_version = 5U;
    net_layer.handled_access_fs = lv::bit(lv::FsAccess::ReadFile);
    net_layer.handled_access_net = lv::bit(lv::NetAccess::ConnectTcp);
    net_layer.rules.push_back(
        lv::PathBeneathRule{sandbox, lv::bit(lv::FsAccess::ReadFile)});
    lv::Policy net_policy;
    net_policy.layers.push_back(net_layer);
    const lv::PolicyVerifier net_verifier(net_policy, vfs);
    expect(!net_verifier.check_network(lv::bit(lv::NetAccess::ConnectTcp)).allowed,
           "handled network access without an allow rule must be denied");
    expect(net_verifier.check_network(lv::bit(lv::NetAccess::BindTcp)).allowed,
           "unhandled network access must remain unrestricted");
}

}

int main()
{
    test_multilayer_monotonic_convergence();
    test_legal_subtree_and_unhandled_semantics();
    test_rename_and_link_refer_escalation();
    test_bind_mount_escape();
    test_symlink_escape();
    test_direct_sensitive_path_reachability();
    test_dangling_sensitive_symlink_audit();
    test_abi_downgrade_truncate_and_ioctl();
    test_allowed_access_validation();
    test_nested_handled_omission();
    test_overlay_boundary();
    test_path_cleanup_and_symlink_relative_resolution();
    test_layer_limit_and_network();

    if (failures != 0) {
        std::cerr << failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all landlock_verify tests passed\n";
    return 0;
}
