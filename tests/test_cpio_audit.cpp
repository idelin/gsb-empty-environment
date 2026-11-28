#include "cpio_audit/cpio_audit.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "test_helpers.hpp"

using cpio_audit::AuditConfig;
using cpio_audit::AuditResult;
using cpio_audit::Code;
using namespace cpio_audit_test;

namespace {

int g_failures = 0;
int g_checks = 0;

void ReportFailure(const std::string& name, const std::string& message) {
    ++g_failures;
    std::cerr << "[FAIL] " << name << ": " << message << '\n';
}

void ExpectTrue(const std::string& name, bool condition,
                const std::string& message = "expected true") {
    ++g_checks;
    if (!condition) {
        ReportFailure(name, message);
    }
}

void ExpectCode(const std::string& name, const AuditResult& result, Code code) {
    ++g_checks;
    if (!result.has_code(code)) {
        ReportFailure(name,
                      "missing expected finding code " +
                          std::to_string(static_cast<int>(code)));
    }
}

void ExpectNoCode(const std::string& name, const AuditResult& result,
                  Code code) {
    ++g_checks;
    if (result.has_code(code)) {
        ReportFailure(name,
                      "unexpected finding code " +
                          std::to_string(static_cast<int>(code)));
    }
}

void ExpectClean(const std::string& name, const AuditResult& result) {
    ++g_checks;
    if (!result.ok()) {
        std::string codes;
        for (const auto& finding : result.findings) {
            codes += std::to_string(static_cast<int>(finding.code));
            codes.push_back(' ');
        }
        ReportFailure(name, "expected no errors, got codes: " + codes);
    }
}

EntrySpec Dir(const std::string& name, std::uint32_t ino) {
    EntrySpec spec;
    spec.name = name;
    spec.mode = kDir | 0755;
    spec.ino = ino;
    return spec;
}

EntrySpec File(const std::string& name, const std::string& data,
               std::uint32_t ino,
               std::uint32_t mode = kReg | 0644) {
    EntrySpec spec;
    spec.name = name;
    spec.data = data;
    spec.mode = mode;
    spec.ino = ino;
    return spec;
}

EntrySpec Symlink(const std::string& name, const std::string& target,
                  std::uint32_t ino) {
    EntrySpec spec;
    spec.name = name;
    spec.data = target;
    spec.mode = kSymlink | 0777;
    spec.ino = ino;
    return spec;
}

// -------------------------------------------------------------------------

void TestValidSingleSegment() {
    const std::string name = "valid single segment";
    std::vector<EntrySpec> entries = {
        Dir("/", 1),
        Dir("/dev", 2),
    };
    EntrySpec null_node = File("/dev/null", "", 3, kChar | 0666);
    null_node.rdevmajor = 1;
    null_node.rdevminor = 3;
    entries.push_back(null_node);
    entries.push_back(Dir("/etc", 4));
    entries.push_back(File("/etc/hostname", "host\n", 5));

    AuditResult result = cpio_audit::Audit(BuildArchive(entries));
    ExpectClean(name, result);
    ExpectTrue(name, result.segment_count == 1, "segment count should be 1");
    ExpectTrue(name, result.entries.size() == entries.size(),
               "all entries should be recorded");
}

void TestValidMultiSegment() {
    const std::string name = "valid concatenated segments";
    std::string first = BuildArchive({
        Dir("/", 1),
        Dir("/etc", 2),
        File("/etc/a", "one", 3),
    });
    std::string second = BuildArchive({
        Dir("/var", 10),
        File("/var/b", "two", 11),
    });

    AuditResult result = cpio_audit::Audit(ConcatSegments({first, second}));
    ExpectClean(name, result);
    ExpectTrue(name, result.segment_count == 2, "segment count should be 2");
}

void TestCrcValidAndTampered() {
    const std::string good_name = "070702 valid checksum";
    std::vector<EntrySpec> entries = {
        Dir("/", 1),
        File("/init", "#!/bin/sh\necho boot\n", 2),
    };
    AuditResult good = cpio_audit::Audit(BuildArchive(entries, true));
    ExpectClean(good_name, good);
    ExpectNoCode(good_name, good, Code::kCrcMismatch);

    const std::string bad_name = "070702 forged checksum";
    EntrySpec tampered = File("/init", "#!/bin/sh\necho boot\n", 2);
    tampered.crc_format = true;
    tampered.check_override = 0xdeadbeef;
    std::string blob;
    AppendEntry(blob, tampered);
    AppendTrailer(blob, true);

    AuditResult bad = cpio_audit::Audit(blob);
    ExpectCode(bad_name, bad, Code::kCrcMismatch);
}

void TestSilentOverwriteInit() {
    const std::string name = "second segment silently overwrites /init";
    std::string first = BuildArchive({
        Dir("/", 1),
        File("/init", "ORIGINAL\n", 2),
    });
    std::string second = BuildArchive({
        File("/init", "MALICIOUS\n", 20),
    });

    AuditResult result = cpio_audit::Audit(ConcatSegments({first, second}));
    ExpectCode(name, result, Code::kCriticalOverwrite);
}

void TestShadowHijackDirectory() {
    const std::string name = "directory replaced by symlink";
    std::string first = BuildArchive({
        Dir("/", 1),
        Dir("/etc", 2),
        File("/etc/host", "a", 3),
    });
    std::string second = BuildArchive({
        Symlink("/etc", "/tmp/evil", 20),
    });

    AuditResult result = cpio_audit::Audit(ConcatSegments({first, second}));
    ExpectCode(name, result, Code::kShadowHijack);
}

void TestHardlinkConsistent() {
    const std::string name = "consistent hardlink group";
    EntrySpec first = File("/etc/app.conf", "shared-bytes", 100);
    first.nlink = 2;
    EntrySpec second = File("/etc/app.conf.bak", "", 100);
    second.nlink = 2;

    AuditResult result = cpio_audit::Audit(BuildArchive({first, second}));
    ExpectClean(name, result);
}

void TestHardlinkCrossZone() {
    const std::string name = "hardlink alias crosses security zones";
    EntrySpec shadow = File("/etc/shadow", "secret", 100);
    shadow.nlink = 2;
    EntrySpec alias = File("/tmp/shadow", "", 100);
    alias.nlink = 2;

    AuditResult result = cpio_audit::Audit(BuildArchive({shadow, alias}));
    ExpectCode(name, result, Code::kHardlinkZoneCross);
}

void TestHardlinkModeConflict() {
    const std::string name = "hardlink mode/type conflict";
    EntrySpec first = File("/etc/a", "data", 100);
    first.nlink = 2;
    EntrySpec second = File("/etc/b", "", 100);
    second.nlink = 2;
    second.mode = kReg | 0755;

    AuditResult result = cpio_audit::Audit(BuildArchive({first, second}));
    ExpectCode(name, result, Code::kHardlinkInconsistent);
}

void TestHardlinkMultipleDataMembers() {
    const std::string name = "multiple hardlink members carry data";
    EntrySpec first = File("/etc/a", "data-one", 100);
    first.nlink = 2;
    EntrySpec second = File("/etc/b", "data-two", 100);
    second.nlink = 2;

    AuditResult result = cpio_audit::Audit(BuildArchive({first, second}));
    ExpectCode(name, result, Code::kHardlinkData);
}

void TestHardlinkDataNotLast() {
    const std::string name = "data member is not the last hardlink entry";
    EntrySpec first = File("/etc/a", "data", 100);
    first.nlink = 2;
    EntrySpec second = File("/etc/b", "", 100);
    second.nlink = 2;
    EntrySpec third = File("/etc/c", "", 100);
    third.nlink = 2;

    AuditResult result =
        cpio_audit::Audit(BuildArchive({first, second, third}));
    ExpectCode(name, result, Code::kHardlinkData);
}

void TestNonZeroNamePadding() {
    const std::string name = "non-zero name alignment padding";
    EntrySpec padded = File("/abcd", "x", 1);  // 6-byte name -> 2 pad bytes
    std::string blob;
    std::size_t entry_offset = AppendEntry(blob, padded);
    // Name "/abcd\0" occupies 110..115; first name pad byte is at 116.
    std::size_t name_pad = entry_offset + 110u + 6u + 1u;
    blob[name_pad] = 'X';
    AppendTrailer(blob);

    AuditResult result = cpio_audit::Audit(blob);
    ExpectCode(name, result, Code::kBadPadding);
}

void TestNonZeroBodyPadding() {
    const std::string name = "non-zero body alignment padding";
    EntrySpec spec = File("/etc/x", "abc", 1);  // 3-byte body -> 1 pad byte
    std::string blob;
    std::size_t entry_offset = AppendEntry(blob, spec);
    std::size_t name_block =
        Align4(110u + std::string("/etc/x").size() + 1u);
    blob[entry_offset + name_block + 3] = static_cast<char>(0x01);
    AppendTrailer(blob);

    AuditResult result = cpio_audit::Audit(blob);
    ExpectCode(name, result, Code::kBadPadding);
}

void TestNonZeroGarbageAfterTrailer() {
    const std::string name = "garbage smuggled between segments";
    std::string first = BuildArchive({Dir("/", 1)});
    std::string second = BuildArchive({Dir("/var", 2)});
    std::string blob = first;
    blob.append(3, '\0');
    blob.push_back(static_cast<char>(0x7f));
    blob.append(second);

    AuditResult result = cpio_audit::Audit(blob);
    ExpectCode(name, result, Code::kGarbageAfterTrailer);
}

void TestPathTraversal() {
    const std::string name = "../ path traversal entry";
    std::string blob = BuildArchive({
        File("/tmp/../../etc/shadow", "x", 1),
    });

    AuditResult result = cpio_audit::Audit(blob);
    ExpectCode(name, result, Code::kPathTraversal);
}

void TestSymlinkEscape() {
    const std::string name = "symlink resolving outside root";
    std::string blob = BuildArchive({
        Dir("/tmp", 1),
        Symlink("/tmp/escape", "/../../etc/shadow", 2),
    });

    AuditResult result = cpio_audit::Audit(blob);
    ExpectCode(name, result, Code::kSymlinkEscape);
}

void TestSymlinkLoop() {
    const std::string name = "symlink loop";
    std::string blob = BuildArchive({
        Symlink("/a", "/b", 1),
        Symlink("/b", "/a", 2),
        File("/a/c", "x", 3),
    });

    AuditResult result = cpio_audit::Audit(blob);
    ExpectCode(name, result, Code::kSymlinkLoop);
}

void TestIllegalDevice() {
    const std::string name = "non-whitelisted device node";
    EntrySpec device = File("/dev/kmem", "", 1, kBlock | 0600);
    device.rdevmajor = 1;
    device.rdevminor = 2;
    std::string blob = BuildArchive({
        Dir("/dev", 9),
        device,
    });

    AuditResult result = cpio_audit::Audit(blob);
    ExpectCode(name, result, Code::kDeviceNotWhitelisted);
}

void TestWhitelistedDevice() {
    const std::string name = "whitelisted /dev/console 5:1";
    EntrySpec console = File("/dev/console", "", 1, kChar | 0600);
    console.rdevmajor = 5;
    console.rdevminor = 1;
    std::string blob = BuildArchive({
        Dir("/dev", 9),
        console,
    });

    AuditResult result = cpio_audit::Audit(blob);
    ExpectClean(name, result);
}

void TestIllegalSuid() {
    const std::string name = "non-whitelisted SUID binary";
    std::string blob = BuildArchive({
        File("/bin/evil", "x", 1, kReg | kSetUid | 0755),
    });

    AuditResult result = cpio_audit::Audit(blob);
    ExpectCode(name, result, Code::kPrivilegedNotWhitelisted);
}

void TestSgidAlsoRejected() {
    const std::string name = "non-whitelisted SGID binary";
    std::string blob = BuildArchive({
        File("/bin/gid", "x", 1, kReg | kSetGid | 0755),
    });

    AuditResult result = cpio_audit::Audit(blob);
    ExpectCode(name, result, Code::kPrivilegedNotWhitelisted);
}

void TestPrivilegedWhitelistOverride() {
    const std::string name = "SUID path allowed by config";
    AuditConfig config;
    config.privileged_whitelist = {"/bin/su"};
    std::string blob = BuildArchive({
        File("/bin/su", "x", 1, kReg | kSetUid | 0755),
    });

    AuditResult result = cpio_audit::Audit(blob, config);
    ExpectClean(name, result);
}

void TestBadHexField() {
    const std::string name = "non-hex byte injected into header field";
    std::string blob = BuildArchive({Dir("/", 1)});
    blob[6 + 13] = ' ';  // corrupt a hex digit inside the ino field

    AuditResult result = cpio_audit::Audit(blob);
    ExpectCode(name, result, Code::kBadHexField);
}

void TestBadMagic() {
    const std::string name = "unknown CPIO magic";
    std::string blob = BuildArchive({Dir("/", 1)});
    blob[0] = '9';

    AuditResult result = cpio_audit::Audit(blob);
    ExpectCode(name, result, Code::kBadMagic);
}

void TestEmbeddedNulName() {
    const std::string name = "embedded NUL inside file name";
    EntrySpec spec = Dir("/etc", 1);
    std::string blob;
    AppendEntry(blob, spec);
    // Force namesize to remain 5 but place a NUL in the middle of the name.
    blob[110 + 2] = '\0';
    AppendTrailer(blob);

    AuditResult result = cpio_audit::Audit(blob);
    ExpectCode(name, result, Code::kBadName);
}

void TestTruncatedBlob() {
    const std::string name = "truncated archive";
    std::string blob = BuildArchive({Dir("/", 1)});
    blob.resize(40);

    AuditResult result = cpio_audit::Audit(blob);
    ExpectCode(name, result, Code::kTruncated);
}

void TestTrailerWithBody() {
    const std::string name = "TRAILER!!! carrying a non-zero body";
    EntrySpec trailer;
    trailer.name = "TRAILER!!!";
    trailer.mode = 0;
    trailer.data = "x";
    std::string blob;
    AppendEntry(blob, trailer);

    AuditResult result = cpio_audit::Audit(blob);
    ExpectCode(name, result, Code::kBadTrailer);
}

void TestSegmentsWithZeroGap() {
    const std::string name = "segments concatenated without extra padding";
    std::string first = BuildArchive({Dir("/", 1)});
    std::string second = BuildArchive({Dir("/var", 2)});
    std::string blob = ConcatSegments({first, second}, 0);

    AuditResult result = cpio_audit::Audit(blob);
    ExpectClean(name, result);
    ExpectTrue(name, result.segment_count == 2, "segment count should be 2");
}

void TestCrcByteSumAccuracy() {
    const std::string name = "070702 byte-sum checksum over real body";
    EntrySpec spec = File("/bin/payload", std::string(300, '\xff'), 1);
    spec.crc_format = true;  // 300 * 255 = 76500, wraps naturally in uint32
    std::string blob;
    AppendEntry(blob, spec);
    AppendTrailer(blob, true);

    AuditResult result = cpio_audit::Audit(blob);
    ExpectClean(name, result);
    ExpectTrue(name, result.entries.size() == 1, "payload entry recorded");
}

void TestDeviceTypeMismatch() {
    const std::string name = "whitelisted path but wrong device type";
    // /dev/null is whitelisted as character 1:3; present it as block instead.
    EntrySpec device = File("/dev/null", "", 1, kBlock | 0666);
    device.rdevmajor = 1;
    device.rdevminor = 3;
    std::string blob = BuildArchive({
        Dir("/dev", 9),
        device,
    });

    AuditResult result = cpio_audit::Audit(blob);
    ExpectCode(name, result, Code::kDeviceNotWhitelisted);
}

void TestMissingTrailer() {
    const std::string name = "segment without TRAILER!!! is rejected";
    std::string blob;
    AppendEntry(blob, Dir("/", 1));  // no trailer appended

    AuditResult result = cpio_audit::Audit(blob);
    ExpectTrue(name, !result.ok(), "unterminated segment must be rejected");
}

}  // namespace

int main() {
    using TestFn = void (*)();
    const TestFn tests[] = {
        TestValidSingleSegment,
        TestValidMultiSegment,
        TestCrcValidAndTampered,
        TestSilentOverwriteInit,
        TestShadowHijackDirectory,
        TestHardlinkConsistent,
        TestHardlinkCrossZone,
        TestHardlinkModeConflict,
        TestHardlinkMultipleDataMembers,
        TestHardlinkDataNotLast,
        TestNonZeroNamePadding,
        TestNonZeroBodyPadding,
        TestNonZeroGarbageAfterTrailer,
        TestPathTraversal,
        TestSymlinkEscape,
        TestSymlinkLoop,
        TestIllegalDevice,
        TestWhitelistedDevice,
        TestIllegalSuid,
        TestSgidAlsoRejected,
        TestPrivilegedWhitelistOverride,
        TestBadHexField,
        TestBadMagic,
        TestEmbeddedNulName,
        TestTruncatedBlob,
        TestTrailerWithBody,
        TestSegmentsWithZeroGap,
        TestCrcByteSumAccuracy,
        TestDeviceTypeMismatch,
        TestMissingTrailer,
    };

    for (TestFn test : tests) {
        test();
    }

    std::cout << "Ran " << (sizeof(tests) / sizeof(tests[0]))
              << " test cases, " << g_checks << " checks, " << g_failures
              << " failures\n";
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
