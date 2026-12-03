#include "iopmp/iopmp_policy.hpp"
#include "test_framework.hpp"

using namespace iopmp;

namespace {

AddressGeometry geom32() {
    return AddressGeometry::create(32, 0).value();
}

Iopmp makeController() {
    return Iopmp::create(IopmpConfig{geom32(), 1, 2, 2}).value();
}

IopmpPolicy goodPolicy() {
    IopmpPolicy policy;
    policy.geometry = geom32();

    DomainPolicy domain;
    domain.rules.push_back(EntryRule{
        AddressMode::Tor, 0x0000, 0x2000, 0, true, false});   // UART RO
    domain.rules.push_back(EntryRule{
        AddressMode::Napot, 0x8000, 0, 64, true, true});     // SRAM RW
    policy.domains.push_back(std::move(domain));

    policy.sources.push_back(SourceMapping{0, 0});
    policy.sources.push_back(SourceMapping{1, 0});
    return policy;
}

}  // namespace

TEST_CASE(bootstrap_locks_policy_and_admits_verified_device) {
    Iopmp controller = makeController();
    SecureBootService service(controller);

    VerifyReport report = service.bootstrap(goodPolicy());
    REQUIRE(report.passed);
    REQUIRE(service.verified());

    auto uartRead =
        service.admitSource(0, 0x1000, AccessType::Read);
    REQUIRE(uartRead.admitted);

    auto uartWrite =
        service.admitSource(0, 0x1000, AccessType::Write);
    REQUIRE(!uartWrite.admitted);
    REQUIRE(uartWrite.reason == Status::Denied);

    auto sram = service.admitSource(1, 0x8010, AccessType::Write);
    REQUIRE(sram.admitted);

    auto outside =
        service.admitSource(0, 0x9000, AccessType::Read);
    REQUIRE(!outside.admitted);
}

TEST_CASE(admission_blocked_before_verification) {
    Iopmp controller = makeController();
    SecureBootService service(controller);
    auto admission = service.admitSource(0, 0x1000, AccessType::Read);
    REQUIRE(!admission.admitted);
    REQUIRE(admission.reason == Status::NotVerified);
}

TEST_CASE(locked_state_rejects_post_boot_rewrites) {
    Iopmp controller = makeController();
    SecureBootService service(controller);
    REQUIRE(service.bootstrap(goodPolicy()).passed);

    // A compromised / faulty driver attempting to widen the UART window.
    Status tampered = controller.programEntry(
        0, 0,
        EntryConfig{AddressMode::Tor,
                    encodeTorTop(0x4000, geom32()).value(), true, true});
    REQUIRE(tampered == Status::DomainLocked);

    // Re-pointing an RRID is blocked by the SRCMD lock as well.
    REQUIRE(controller.mapSource(0, 0) == Status::SrcmdLocked);

    // Re-verification still passes because nothing actually changed.
    REQUIRE(service.verifyPolicy(goodPolicy()).passed);
}

TEST_CASE(verify_detects_priority_conflict) {
    Iopmp controller = makeController();
    SecureBootService service(controller);

    IopmpPolicy policy = goodPolicy();
    // Widen entry 0 to [0, 0x4000) RO, then place a NAPOT region inside it
    // with write permission: the lower-index entry shadows entry 1.
    policy.domains[0].rules[0] =
        EntryRule{AddressMode::Tor, 0x0000, 0x4000, 0, true, false};
    policy.domains[0].rules[1] =
        EntryRule{AddressMode::Napot, 0x2000, 0, 64, true, true};

    VerifyReport report = service.bootstrap(policy);
    REQUIRE(!report.passed);
    bool sawConflict = false;
    for (const VerificationFinding& finding : report.findings) {
        if (finding.issue == VerificationIssue::PriorityConflict) {
            sawConflict = true;
        }
    }
    REQUIRE(sawConflict);
    REQUIRE(!service.verified());
}

TEST_CASE(programming_aborts_on_misaligned_napot) {
    Iopmp controller = makeController();
    SecureBootService service(controller);

    IopmpPolicy policy = goodPolicy();
    policy.domains[0].rules[1] =
        EntryRule{AddressMode::Napot, 0x8008, 0, 64, true, true};

    VerifyReport report = service.bootstrap(policy);
    REQUIRE(!report.passed);
    REQUIRE(!service.verified());
    bool sawInvalid = false;
    for (const VerificationFinding& finding : report.findings) {
        if (finding.issue == VerificationIssue::InvalidRule) {
            sawInvalid = true;
        }
    }
    REQUIRE(sawInvalid);
}

TEST_CASE(verify_flags_unmapped_rrid) {
    Iopmp controller = makeController();
    SecureBootService service(controller);
    IopmpPolicy policy = goodPolicy();
    REQUIRE(service.bootstrap(policy).passed);

    IopmpPolicy changed = policy;
    changed.sources.push_back(SourceMapping{99, 0});  // exceeds table width
    // Table width mismatch surfaces as a source-count finding first.
    VerifyReport report = service.verifyPolicy(changed);
    REQUIRE(!report.passed);
}

int main() {
    return iopmp_test::runAll();
}
