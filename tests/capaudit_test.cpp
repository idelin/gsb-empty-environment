#include <cstdlib>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#include "capaudit/capabilities.hpp"
#include "capaudit/credentials.hpp"
#include "capaudit/execve.hpp"
#include "capaudit/reachability.hpp"
#include "capaudit/vfs_caps.hpp"

using namespace capaudit;

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const std::string& label) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "FAIL: " << label << "\n";
    }
}

template <typename T>
void check(const T& result, const std::string& label) {
    check(static_cast<bool>(result), label);
}

void checkEq(CapSet got, CapSet want, const std::string& label) {
    check(got == want, label + " (capset mismatch)");
}

void run(const std::string& name, const std::function<void()>& body) {
    std::cout << "[ RUN  ] " << name << "\n";
    try {
        body();
    } catch (const std::exception& ex) {
        ++g_failures;
        std::cerr << "FAIL: " << name << " threw: " << ex.what() << "\n";
    }
    std::cout << "[ DONE ] " << name << "\n";
}

std::vector<std::uint8_t> v2Bytes(CapSet fP, CapSet fI, bool fE) {
    return encodeVfsCap(makeFileCapV2(fP, fI, fE));
}

std::vector<std::uint8_t> v3Bytes(CapSet fP, CapSet fI, bool fE,
                                  std::uint32_t rootid) {
    return encodeVfsCap(makeFileCapV3(fP, fI, fE, rootid));
}

// Standard capabilities(7) formula on ambient and file-capability images.
void testExecveFormula() {
    ProcCreds proc = ProcCreds::unprivileged();
    proc.pB = ALL_CAPS;

    proc.pP = CapSet{CAP_NET_RAW};
    proc.pI = CapSet{CAP_NET_RAW};
    RaiseResult raised = simulateAmbientRaise(proc, CAP_NET_RAW);
    check(raised, "ambient raise succeeds when cap in pP,pI,pB");
    proc = raised.next;
    check(proc.pA.contains(CAP_NET_RAW), "pA contains cap_net_raw");

    FileCreds plain = FileCreds::plain("/usr/bin/ls");
    ExecResult r1 = simulateExecve(proc, plain);
    check(r1, "exec plain image succeeds");
    check(!r1.privilegedImage, "plain image is not privileged");
    checkEq(r1.next.pA, CapSet{CAP_NET_RAW}, "ambient preserved on plain exec");
    checkEq(r1.next.pE, CapSet{CAP_NET_RAW}, "pE = ambient when fE false");
    checkEq(r1.next.pP, CapSet{CAP_NET_RAW}, "pP includes ambient");

    ProcCreds proc2 = ProcCreds::unprivileged();
    proc2.pB = ALL_CAPS;
    proc2.pI = CapSet{CAP_SYS_PTRACE, CAP_NET_RAW};
    FileCreds fc = FileCreds::plain("/usr/bin/tool");
    fc.setFileCaps(makeFileCapV2(CapSet{CAP_SYS_ADMIN, CAP_NET_RAW},
                                 CapSet{CAP_SYS_PTRACE}, true));
    ExecResult r2 = simulateExecve(proc2, fc);
    check(r2, "exec file-cap image succeeds");
    check(r2.privilegedImage, "file-cap image is privileged");
    checkEq(r2.next.pA, NO_CAPS, "privileged image clears ambient");
    checkEq(r2.next.pP,
            (CapSet{CAP_SYS_ADMIN, CAP_NET_RAW, CAP_SYS_PTRACE}),
            "pP = (pI&fI)|(fP&pB)");
    checkEq(r2.next.pE, r2.next.pP, "fE=1 makes pE equal pP");
    checkEq(r2.next.pI, proc2.pI, "inheritable preserved");
    checkEq(r2.next.pB, proc2.pB, "bounding preserved");

    ProcCreds proc3 = ProcCreds::unprivileged();
    proc3.pB = CapSet{CAP_NET_RAW};
    FileCreds bounded = FileCreds::plain("/x");
    bounded.setFileCaps(makeFileCapV2(
        CapSet{CAP_SYS_ADMIN, CAP_NET_RAW}, NO_CAPS, true));
    ExecResult r3 = simulateExecve(proc3, bounded);
    check(r3, "bounded exec succeeds");
    checkEq(r3.next.pP, CapSet{CAP_NET_RAW}, "fP limited by bounding set");
}

void testNoNewPrivs() {
    ProcCreds proc = ProcCreds::unprivileged();
    proc.noNewPrivs = true;

    FileCreds suid = FileCreds::setUidRoot("/usr/bin/su");
    ExecResult r1 = simulateExecve(proc, suid);
    check(!r1, "NNP blocks setuid-root escalation");
    check(r1.status == ExecStatus::NoNewPrivsBlocked,
          "NNP status reported for setuid-root");
    check(r1.next.pP == NO_CAPS, "no caps granted under NNP setuid");

    FileCreds fc = FileCreds::plain("/usr/bin/fcap");
    fc.setFileCaps(makeFileCapV2(CapSet{CAP_SYS_ADMIN}, NO_CAPS, true));
    ExecResult r2 = simulateExecve(proc, fc);
    check(!r2, "NNP blocks file-cap escalation");
    check(r2.status == ExecStatus::NoNewPrivsBlocked,
          "NNP status reported for file caps");

    ProcCreds proc2 = ProcCreds::unprivileged();
    proc2.noNewPrivs = true;
    proc2.pP = CapSet{CAP_NET_RAW};
    proc2.pI = CapSet{CAP_NET_RAW};
    FileCreds fi = FileCreds::plain("/usr/bin/inh");
    fi.setFileCaps(makeFileCapV2(NO_CAPS, CapSet{CAP_NET_RAW}, false));
    ExecResult r3 = simulateExecve(proc2, fi);
    check(r3, "NNP allows pI&fI path without widening pP");
    checkEq(r3.next.pP, CapSet{CAP_NET_RAW}, "pP unchanged under NNP inheritable");

    RaiseResult raised = simulateAmbientRaise(proc2, CAP_NET_RAW);
    check(raised, "ambient raise under NNP works");
    ExecResult r4 = simulateExecve(raised.next, FileCreds::plain("/bin/sh"));
    check(r4, "NNP plain exec with ambient succeeds");
    check(r4.next.pA.contains(CAP_NET_RAW), "ambient carried under NNP");

    SearchConfig nnpConfig;
    nnpConfig.targetCaps = CapSet{CAP_SYS_ADMIN, CAP_SETUID};
    std::vector<FileCreds> nnpFiles{suid, fc};
    SearchReport nnpReport = runReachability(proc, nnpFiles, nnpConfig);
    check(!nnpReport.vulnerable(), "NNP search reports no escalation finding");
    check(nnpReport.blockedAttempts >= 2u, "NNP search counts blocked attempts");
}

void testSecbitNoRoot() {
    FileCreds suid = FileCreds::setUidRoot("/usr/bin/ping-suid");

    ProcCreds plain = ProcCreds::unprivileged();
    ExecResult without = simulateExecve(plain, suid);
    check(without, "setuid-root grants full set without NOROOT");
    check(without.next.pE == ALL_CAPS, "legacy root gets full bounding caps");
    check(without.next.euid == 0u, "euid becomes root");

    ProcCreds locked = ProcCreds::unprivileged();
    locked.secureBits = SECBIT_NOROOT | SECBIT_NOROOT_LOCKED;
    ExecResult with = simulateExecve(locked, suid);
    check(with, "exec still proceeds under NOROOT");
    check(!with.privilegedImage, "setuid-root not privileged under NOROOT");
    check(with.next.pP == NO_CAPS, "NOROOT strips root capability grant");
    check(with.next.pE == NO_CAPS, "NOROOT leaves no effective caps");

    ProcCreds root = ProcCreds::root();
    root.secureBits = SECBIT_NOROOT;
    ExecResult asRoot = simulateExecve(root, FileCreds::plain("/bin/sh"));
    check(asRoot, "root exec succeeds under NOROOT");
    check(asRoot.next.pP == ALL_CAPS, "root keeps full permitted under NOROOT");

    ProcCreds nr = ProcCreds::unprivileged();
    nr.secureBits = SECBIT_NOROOT;
    FileCreds rootV2 = FileCreds::plain("/usr/bin/v2");
    rootV2.setFileCaps(makeFileCapV2(CapSet{CAP_SYS_ADMIN}, NO_CAPS, true));
    ExecResult rv2 = simulateExecve(nr, rootV2);
    check(rv2 && !rv2.privilegedImage, "NOROOT neutralizes root-owned v2 caps");

    UserNamespace ns;
    ns.uidMap.push_back({1000u, 1000u, 1u});
    FileCreds v3 = FileCreds::plain("/usr/bin/v3");
    v3.setFileCaps(makeFileCapV3(CapSet{CAP_SYS_PTRACE}, NO_CAPS, true, 1000u));
    ExecResult rv3 = simulateExecve(nr, v3, &ns);
    check(rv3 && rv3.privilegedImage, "NOROOT keeps non-root-owned v3 caps");
    check(rv3.next.pE.contains(CAP_SYS_PTRACE), "v3 non-root cap effective");
}

void testMultiHopReachability() {
    ProcCreds start = ProcCreds::unprivileged();

    FileCreds launcher = FileCreds::setUidRoot("/usr/bin/launcher");
    FileCreds relay = FileCreds::plain("/usr/bin/relay");
    relay.setFileCaps(makeFileCapV2(NO_CAPS, CapSet{CAP_SYS_PTRACE}, false));
    FileCreds admin = FileCreds::plain("/usr/bin/admin");
    admin.setFileCaps(makeFileCapV2(
        CapSet{CAP_SYS_ADMIN}, CapSet{CAP_SYS_ADMIN}, true));

    std::vector<FileCreds> files{launcher, relay, admin};
    SearchConfig config;
    config.targetCaps = CapSet{CAP_SYS_ADMIN, CAP_SYS_PTRACE};
    SearchReport report = runReachability(start, files, config);

    check(!report.findings.empty(), "multi-hop search finds escalation");
    bool sysAdmin = false;
    bool sysPtrace = false;
    for (const Finding& finding : report.findings) {
        sysAdmin = sysAdmin || finding.cap == CAP_SYS_ADMIN;
        sysPtrace = sysPtrace || finding.cap == CAP_SYS_PTRACE;
        check(!finding.chain.empty(), "finding carries an ordered chain");
        check(finding.chain.front().kind == StepKind::Start,
              "chain starts at start");
    }
    check(sysAdmin, "CAP_SYS_ADMIN reachable");
    check(sysPtrace, "CAP_SYS_PTRACE reachable");

    ProcCreds seeded = ProcCreds::unprivileged();
    seeded.pP = CapSet{CAP_DAC_READ_SEARCH};
    seeded.pI = CapSet{CAP_DAC_READ_SEARCH};
    std::vector<FileCreds> plainFiles{FileCreds::plain("/bin/sh"),
                                      FileCreds::plain("/bin/cat")};
    SearchConfig ambientConfig;
    ambientConfig.targetCaps = CapSet{CAP_DAC_READ_SEARCH};
    SearchReport ambientReport =
        runReachability(seeded, plainFiles, ambientConfig);
    check(!ambientReport.findings.empty(), "ambient chain reported");
    bool ambientPattern = false;
    for (const Finding& finding : ambientReport.findings) {
        ambientPattern = ambientPattern ||
                         finding.pattern ==
                             FindingPattern::AmbientThroughBinary;
    }
    check(ambientPattern, "ambient-through-binary pattern classified");

    ProcCreds inhStart = ProcCreds::unprivileged();
    inhStart.pP = CapSet{CAP_SYS_PTRACE};
    inhStart.pI = CapSet{CAP_SYS_PTRACE};
    inhStart.pE = NO_CAPS;  // target must become effective only via the fI image
    FileCreds fiOnly = FileCreds::plain("/usr/bin/fi");
    fiOnly.setFileCaps(makeFileCapV2(NO_CAPS, CapSet{CAP_SYS_PTRACE}, true));
    SearchConfig fiConfig;
    fiConfig.targetCaps = CapSet{CAP_SYS_PTRACE};
    SearchReport fiReport = runReachability(inhStart, {fiOnly}, fiConfig);
    bool inhPattern = false;
    for (const Finding& finding : fiReport.findings) {
        inhPattern = inhPattern ||
                     finding.pattern == FindingPattern::InheritableMatch;
    }
    check(inhPattern, "fI+pI grant classified as inheritable match");
}

void testMalformedXattr() {
    check(!parseVfsCap(std::vector<std::uint8_t>{}), "empty payload rejected");

    std::vector<std::uint8_t> badLen(19u, 0u);
    check(parseVfsCap(badLen).error == ParseError::BadLength,
          "wrong v2 length rejected");

    std::vector<std::uint8_t> badV3Len(23u, 0u);
    check(parseVfsCap(badV3Len).error == ParseError::BadLength,
          "wrong v3 length rejected");

    std::vector<std::uint8_t> badMagic =
        v2Bytes(NO_CAPS, NO_CAPS, false);
    badMagic[3u] = 0x09u;
    check(parseVfsCap(badMagic).error == ParseError::UnknownRevision,
          "unknown revision rejected");

    std::vector<std::uint8_t> reserved =
        v2Bytes(NO_CAPS, NO_CAPS, false);
    reserved[0u] = 0x02u;
    check(parseVfsCap(reserved).error == ParseError::ReservedFlagsSet,
          "reserved flags rejected");

    std::vector<std::uint8_t> unknown =
        v2Bytes(NO_CAPS, NO_CAPS, false);
    writeLe32(unknown, 8u, 0x00000200u);  // fP high word bit 9 -> cap 32+9=41
    check(parseVfsCap(unknown).error == ParseError::UnknownCapBits,
          "unknown capability bit rejected");

    std::vector<std::uint8_t> v1(XATTR_CAPS_SZ_1, 0u);
    writeLe32(v1, 0u, VFS_CAP_REVISION_1);
    check(parseVfsCap(v1).error == ParseError::UnsupportedV1,
          "revision 1 payload rejected by policy");

    ParseResult good2 = parseVfsCap(v2Bytes(
        CapSet{CAP_BPF, CAP_CHECKPOINT_RESTORE}, CapSet{CAP_SETUID}, true));
    check(good2 && good2.cap.revision == CapRevision::V2, "valid v2 parsed");
    check(good2.cap.fP.contains(CAP_CHECKPOINT_RESTORE), "cap 40 parsed");
    check(good2.cap.fE, "v2 effective bit parsed");

    std::vector<std::uint8_t> v3 =
        v3Bytes(CapSet{CAP_SYS_MODULE}, NO_CAPS, false, 1234u);
    check(v3.size() == XATTR_CAPS_SZ_3, "v3 encodes to 24 bytes");
    ParseResult good3 = parseVfsCap(v3);
    check(good3 && good3.cap.revision == CapRevision::V3, "valid v3 parsed");
    check(good3.cap.rootid == 1234u, "v3 rootid parsed");
    check(!good3.cap.fE, "v3 effective bit parsed as false");

    std::vector<std::uint8_t> roundTrip =
        encodeVfsCap(parseVfsCap(v3).cap);
    check(roundTrip == v3, "v3 encode/decode round-trips byte-for-byte");

    FileCreds malformed = FileCreds::plain("/usr/bin/broken");
    malformed.setFileCapsBytes(badLen);
    check(!malformed.hasFileCaps &&
              malformed.capParseError == ParseError::BadLength,
          "FileCreds records parse failure");
    ExecResult exec = simulateExecve(ProcCreds::unprivileged(), malformed);
    check(!exec && exec.status == ExecStatus::MalformedFileCaps,
          "execve refuses malformed security.capability");
}

void testInvariantsAndV3Namespace() {
    ProcCreds proc = ProcCreds::unprivileged();
    proc.pE = CapSet{CAP_SYS_ADMIN};  // not in pP
    auto v1 = checkProcInvariants(proc);
    check(!v1.empty() &&
              v1.front().code == InvariantCode::EffectiveNotSubsetPermitted,
          "pE not subset pP detected");

    ProcCreds proc2 = ProcCreds::unprivileged();
    proc2.pP = CapSet{CAP_NET_RAW};
    proc2.pI = NO_CAPS;
    proc2.pA = CapSet{CAP_NET_RAW};  // not in pI
    auto v2 = checkProcInvariants(proc2);
    bool ambientInh = false;
    for (const auto& violation : v2) {
        ambientInh = ambientInh ||
                     violation.code == InvariantCode::AmbientNotSubsetInheritable;
    }
    check(ambientInh, "pA not subset pI detected");

    RaiseResult blocked = simulateAmbientRaise(ProcCreds::unprivileged(),
                                               CAP_SYS_ADMIN);
    check(!blocked && blocked.status == RaiseStatus::NotInPermitted,
          "ambient raise without pP rejected");

    ProcCreds secured = ProcCreds::unprivileged();
    secured.secureBits = SECBIT_NO_CAP_AMBIENT;
    secured.pP = CapSet{CAP_NET_RAW};
    secured.pI = CapSet{CAP_NET_RAW};
    RaiseResult secBlocked = simulateAmbientRaise(secured, CAP_NET_RAW);
    check(!secBlocked &&
              secBlocked.status == RaiseStatus::AmbientBlockedBySecurebit,
          "SECBIT_NO_CAP_AMBIENT blocks raise");

    // v3 rootid that maps to host root is a cross-namespace escalation.
    UserNamespace ns;
    ns.uidMap.push_back({0u, 0u, 1u});  // inner root -> host root
    ProcCreds start = ProcCreds::unprivileged();
    FileCreds v3Root = FileCreds::plain("/usr/bin/v3root");
    v3Root.setFileCaps(
        makeFileCapV3(CapSet{CAP_SYS_ADMIN}, NO_CAPS, true, 0u));
    SearchConfig config;
    config.targetCaps = CapSet{CAP_SYS_ADMIN};
    SearchReport report = runReachability(start, {v3Root}, config, &ns);
    check(!report.findings.empty(), "v3 host-root mapping yields finding");
    check(report.findings.front().pattern ==
              FindingPattern::V3RootIdCrossNamespace,
          "v3 rootid cross-namespace pattern classified");

    // Unmapped v3 rootid contributes no capabilities.
    UserNamespace emptyNs;
    FileCreds unmapped = FileCreds::plain("/usr/bin/v3unmapped");
    unmapped.setFileCaps(
        makeFileCapV3(CapSet{CAP_SYS_ADMIN}, NO_CAPS, true, 4096u));
    ExecResult r = simulateExecve(ProcCreds::unprivileged(), unmapped,
                                  &emptyNs);
    check(r && r.rootIdUnmapped, "unmapped v3 rootid flagged");
    check(!r.privilegedImage, "unmapped v3 file is capability-neutral");
}

void testKeepCapsAndSetuid() {
    ProcCreds root = ProcCreds::root();

    SetUidResult dropped = simulateSetUid(root, 1000u);
    check(dropped, "root setuid to non-root succeeds");
    check(dropped.next.pP == NO_CAPS, "default root drop clears permitted");
    check(dropped.next.pE == NO_CAPS, "default root drop clears effective");
    check(dropped.next.pA == NO_CAPS, "root drop clears ambient");

    ProcCreds keep = ProcCreds::root();
    keep.secureBits = SECBIT_KEEP_CAPS;
    SetUidResult kept = simulateSetUid(keep, 1000u);
    check(kept.next.pP == ALL_CAPS, "SECBIT_KEEP_CAPS retains permitted");
    check(kept.next.pE == ALL_CAPS, "SECBIT_KEEP_CAPS retains effective");
    check(!kept.next.secureBitSet(SECBIT_KEEP_CAPS),
          "one-shot KEEP_CAPS consumed when unlocked");

    ProcCreds fixup = ProcCreds::root();
    fixup.secureBits = SECBIT_NO_SETUID_FIXUP;
    SetUidResult fixed = simulateSetUid(fixup, 1000u);
    check(fixed.next.pP == ALL_CAPS,
          "SECBIT_NO_SETUID_FIXUP retains permitted on uid drop");
}

}  // namespace

int main() {
    run("execve_formula", testExecveFormula);
    run("no_new_privs", testNoNewPrivs);
    run("secbit_noroot", testSecbitNoRoot);
    run("multihop_reachability", testMultiHopReachability);
    run("malformed_xattr", testMalformedXattr);
    run("invariants_and_v3_namespace", testInvariantsAndV3Namespace);
    run("keep_caps_and_setuid", testKeepCapsAndSetuid);
    if (g_failures != 0) {
        std::cerr << g_failures << " failure(s) out of " << g_checks
                  << " checks\n";
        return EXIT_FAILURE;
    }
    std::cout << "all " << g_checks << " checks passed\n";
    return EXIT_SUCCESS;
}
