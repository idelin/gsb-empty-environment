#include "landlock/engine.hpp"

#include <cstdint>
#include <iostream>
#include <string>

using namespace landlock_sim;

namespace {

int g_check_count = 0;
int g_failure_count = 0;

void reportCheck(
    bool condition, const char* expression, const char* file, int line) {
    ++g_check_count;
    if (!condition) {
        ++g_failure_count;
        std::cerr << "CHECK FAILED " << file << ':' << line << " : "
                  << expression << '\n';
    }
}

#define CHECK(condition) \
    reportCheck(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define CHECK_EQ(actual, expected)                                                  \
    do {                                                                           \
        const auto& actual_value = (actual);                                       \
        const auto& expected_value = (expected);                                   \
        reportCheck(                                                               \
            actual_value == expected_value, #actual " == " #expected,              \
            __FILE__, __LINE__);                                                   \
        if (!(actual_value == expected_value)) {                                   \
            std::cerr << "  actual:   " << actual_value << '\n';                  \
            std::cerr << "  expected: " << expected_value << '\n';                \
        }                                                                          \
    } while (0)

bool decisionContains(const PolicyDecision& decision, const std::string& text) {
    if (decision.reason.find(text) != std::string::npos) {
        return true;
    }
    for (const std::string& trace_line : decision.trace) {
        if (trace_line.find(text) != std::string::npos) {
            return true;
        }
    }
    return false;
}

DomainConfig makeDomainConfig(
    int abi, std::uint64_t fs_mask, std::uint64_t net_mask, std::string name) {
    DomainConfig config;
    config.abi = abi;
    config.handled_fs = fs_mask;
    config.handled_net = net_mask;
    config.name = std::move(name);
    return config;
}

void addThreeFullDomains(LandlockEngine& engine, const std::string& prefix) {
    for (int layer = 0; layer < 3; ++layer) {
        engine.addDomain(makeDomainConfig(
            5, kFsAbi5Mask, 0, prefix + "-layer-" + std::to_string(layer)));
    }
}

void testAbiMasksAndReservedBits() {
    std::cout << "[test] ABI masks and reserved bits\n";

    CHECK_EQ(kFsMakeSym, std::uint64_t{1} << 12);
    CHECK_EQ(kFsRefer, std::uint64_t{1} << 13);
    CHECK_EQ(kFsTruncate, std::uint64_t{1} << 14);
    CHECK_EQ(kFsIoctlDev, std::uint64_t{1} << 15);
    CHECK_EQ(fsMaskForAbiVersion(1), std::uint64_t{0x1FFF});
    CHECK_EQ(fsMaskForAbiVersion(2), std::uint64_t{0x3FFF});
    CHECK_EQ(fsMaskForAbiVersion(3), std::uint64_t{0x7FFF});
    CHECK_EQ(fsMaskForAbiVersion(4), std::uint64_t{0x7FFF});
    CHECK_EQ(fsMaskForAbiVersion(5), std::uint64_t{0xFFFF});
    CHECK_EQ(netMaskForAbiVersion(1), std::uint64_t{0});
    CHECK_EQ(netMaskForAbiVersion(3), std::uint64_t{0});
    CHECK_EQ(netMaskForAbiVersion(4), kNetKnownMask);
    CHECK_EQ(netMaskForAbiVersion(5), kNetKnownMask);

    const MaskCheck mixed = checkFsMask(
        1, kFsAbi5Mask | (std::uint64_t{1} << 20));
    CHECK(!mixed.valid);
    CHECK_EQ(mixed.reserved_bits, std::uint64_t{1} << 20);
    CHECK_EQ(mixed.accepted, kFsAbi1Mask);
    CHECK_EQ(mixed.unsupported_by_abi, kFsAbi5Mask & ~kFsAbi1Mask);

    const MaskCheck refer_on_abi1 = checkFsMask(1, kFsRefer);
    CHECK(refer_on_abi1.valid);
    CHECK_EQ(refer_on_abi1.accepted, std::uint64_t{0});
    CHECK_EQ(refer_on_abi1.unsupported_by_abi, kFsRefer);

    bool threw = false;
    try {
        Domain invalid_fs(
            makeDomainConfig(5, kFsAbi5Mask | (std::uint64_t{1} << 16), 0, "bad"));
    } catch (const PolicyError&) {
        threw = true;
    }
    CHECK(threw);

    threw = false;
    try {
        Domain invalid_net(
            makeDomainConfig(4, 0, kNetKnownMask | (std::uint64_t{1} << 2), "bad"));
    } catch (const PolicyError&) {
        threw = true;
    }
    CHECK(threw);

    Domain degraded = Domain(makeDomainConfig(
        1, kFsRefer, kNetKnownMask, "abi1-degraded"));
    CHECK_EQ(degraded.abi(), 1);
    CHECK_EQ(degraded.handledFs(), std::uint64_t{0});
    CHECK_EQ(degraded.handledNet(), std::uint64_t{0});
    CHECK_EQ(degraded.unsupportedFsMask(), kFsRefer);
    CHECK_EQ(degraded.unsupportedNetMask(), kNetKnownMask);

    Domain abi4 = Domain(makeDomainConfig(4, kFsAbi5Mask, kNetKnownMask, "abi4"));
    CHECK_EQ(abi4.handledFs(), kFsAbi4Mask);
    CHECK_EQ(abi4.unsupportedFsMask(), kFsIoctlDev);
    CHECK_EQ(abi4.handledNet(), kNetKnownMask);
}

void testThreeLayerIntersection() {
    std::cout << "[test] three-layer domain intersection\n";

    LandlockEngine engine;
    VirtualFileSystem& filesystem = engine.filesystem();
    filesystem.createDirectory("/app");
    filesystem.createDirectory("/app/bin");
    filesystem.createDirectory("/app/data");
    filesystem.createFile("/app/bin/tool");
    filesystem.createFile("/app/data/note");

    engine.addDomain(makeDomainConfig(5, kFsAbi5Mask, 0, "outer"));
    engine.addDomain(makeDomainConfig(5, kFsAbi5Mask, 0, "middle"));
    engine.addDomain(makeDomainConfig(5, kFsAbi5Mask, 0, "inner"));
    CHECK_EQ(engine.domainCount(), std::size_t{3});

    engine.addFsRule(
        0, "/app", kFsReadFile | kFsReadDir | kFsExecute, "outer hierarchy");
    engine.addFsRule(
        1, "/app/bin",
        kFsReadFile | kFsExecute | kFsWriteFile, "middle bin");
    engine.addFsRule(
        1, "/app/data",
        kFsReadFile | kFsReadDir | kFsWriteFile, "middle data");
    engine.addFsRule(
        2, "/app/bin/tool",
        kFsReadFile | kFsExecute | kFsWriteFile, "inner tool");
    engine.addFsRule(
        2, "/app/bin", kFsReadFile | kFsExecute, "inner bin");

    const PolicyDecision execute_tool =
        engine.checkFsPath("/app/bin/tool", kFsExecute);
    CHECK(execute_tool.allowed);
    CHECK_EQ(execute_tool.code, std::string("OK"));

    const PolicyDecision read_tool =
        engine.checkFsPath("/app/bin/tool", kFsReadFile);
    CHECK(read_tool.allowed);

    const std::uint64_t tool_inode = filesystem.resolve("/app/bin/tool");
    const PolicyDecision by_inode =
        engine.checkFsInode(tool_inode, kFsExecute);
    CHECK(by_inode.allowed);

    const PolicyDecision read_data =
        engine.checkFsPath("/app/data/note", kFsReadFile);
    CHECK(!read_data.allowed);
    CHECK(read_data.blocking_domain.has_value());
    CHECK_EQ(read_data.blocking_domain.value(), std::size_t{2});

    const PolicyDecision write_tool =
        engine.checkFsPath("/app/bin/tool", kFsWriteFile);
    CHECK(!write_tool.allowed);
    CHECK(write_tool.blocking_domain.has_value());
    CHECK_EQ(write_tool.blocking_domain.value(), std::size_t{0});
    CHECK_EQ(write_tool.missing_fs, kFsWriteFile);

    const PolicyDecision write_data =
        engine.checkFsPath("/app/data/note", kFsWriteFile);
    CHECK(!write_data.allowed);
    CHECK(write_data.blocking_domain.has_value());
    CHECK_EQ(write_data.blocking_domain.value(), std::size_t{0});
}

void testRenamePrivilegeEscalationBlocked() {
    std::cout << "[test] cross-directory rename escape blocking\n";

    LandlockEngine engine;
    VirtualFileSystem& filesystem = engine.filesystem();
    filesystem.createDirectory("/sandbox/source");
    filesystem.createDirectory("/sandbox/dest");
    filesystem.createFile("/sandbox/source/secret.txt");
    addThreeFullDomains(engine, "escape");

    const std::uint64_t source_rule =
        kFsReadFile | kFsReadDir | kFsRefer | kFsRemoveFile;
    const std::uint64_t wide_destination_rule =
        kFsReadFile | kFsWriteFile | kFsExecute | kFsReadDir |
        kFsRefer | kFsMakeReg;
    for (std::size_t layer = 0; layer < 3; ++layer) {
        engine.addFsRule(layer, "/sandbox/source", source_rule);
        engine.addFsRule(layer, "/sandbox/dest", wide_destination_rule);
    }

    const PolicyDecision rename_escape = engine.checkRename(
        "/sandbox/source/secret.txt", "/sandbox/dest/secret.txt");
    CHECK(!rename_escape.allowed);
    CHECK_EQ(rename_escape.code, std::string("EXDEV"));
    CHECK((rename_escape.extra_inherited_fs &
           (kFsWriteFile | kFsExecute)) == (kFsWriteFile | kFsExecute));
    CHECK_EQ(
        rename_escape.source_inherited_fs,
        kFsReadFile | kFsReadDir | kFsRefer | kFsRemoveFile);
    CHECK_EQ(
        rename_escape.destination_inherited_fs,
        kFsReadFile | kFsReadDir | kFsWriteFile | kFsExecute |
        kFsRefer | kFsMakeReg);
    CHECK_EQ(
        rename_escape.extra_inherited_fs,
        kFsWriteFile | kFsExecute | kFsMakeReg);

    const PolicyDecision hard_link_escape = engine.checkHardLink(
        "/sandbox/source/secret.txt", "/sandbox/dest/secret-link");
    CHECK(!hard_link_escape.allowed);
    CHECK_EQ(hard_link_escape.code, std::string("EXDEV"));
    CHECK((hard_link_escape.extra_inherited_fs & kFsWriteFile) != 0);
}

void testSafeRenameSubsetAndReferBoundaries() {
    std::cout << "[test] safe rename subset and REFER boundaries\n";

    LandlockEngine safe;
    VirtualFileSystem& filesystem = safe.filesystem();
    filesystem.createDirectory("/work/source");
    filesystem.createDirectory("/work/archive");
    filesystem.createFile("/work/source/app");
    addThreeFullDomains(safe, "safe");

    const std::uint64_t broad_source_rule =
        kFsReadFile | kFsWriteFile | kFsExecute | kFsReadDir |
        kFsTruncate | kFsRefer | kFsRemoveFile | kFsMakeReg;
    const std::uint64_t narrow_destination_rule =
        kFsReadFile | kFsReadDir | kFsRefer | kFsMakeReg;
    for (std::size_t layer = 0; layer < 3; ++layer) {
        safe.addFsRule(layer, "/work/source", broad_source_rule);
        safe.addFsRule(layer, "/work/archive", narrow_destination_rule);
    }

    const PolicyDecision safe_rename =
        safe.checkRename("/work/source/app", "/work/archive/app");
    CHECK(safe_rename.allowed);
    CHECK_EQ(safe_rename.code, std::string("OK"));
    CHECK_EQ(safe_rename.extra_inherited_fs, std::uint64_t{0});

    const PolicyDecision safe_hard_link = safe.checkHardLink(
        "/work/source/app", "/work/archive/app-link");
    CHECK(safe_hard_link.allowed);

    const PolicyDecision same_parent = safe.checkRename(
        "/work/source/app", "/work/source/app-renamed");
    CHECK(same_parent.allowed);

    LandlockEngine missing_refer;
    VirtualFileSystem& missing_fs = missing_refer.filesystem();
    missing_fs.createDirectory("/refer/source");
    missing_fs.createDirectory("/refer/dest");
    missing_fs.createFile("/refer/source/file");
    missing_refer.addDomain(
        makeDomainConfig(5, kFsAbi5Mask, 0, "missing-refer"));
    missing_refer.addFsRule(
        0, "/refer/source",
        kFsReadFile | kFsRefer | kFsRemoveFile);
    missing_refer.addFsRule(
        0, "/refer/dest", kFsReadFile | kFsMakeReg);
    const PolicyDecision no_refer = missing_refer.checkRename(
        "/refer/source/file", "/refer/dest/file");
    CHECK(!no_refer.allowed);
    CHECK_EQ(no_refer.code, std::string("EXDEV"));
    CHECK(decisionContains(no_refer, "REFER"));

    LandlockEngine abi1_rename;
    VirtualFileSystem& abi1_fs = abi1_rename.filesystem();
    abi1_fs.createDirectory("/abi1/source");
    abi1_fs.createDirectory("/abi1/dest");
    abi1_fs.createFile("/abi1/source/file");
    abi1_rename.addDomain(
        makeDomainConfig(1, kFsAbi1Mask, 0, "abi1"));
    abi1_rename.addFsRule(0, "/abi1/source", kFsAbi1Mask);
    abi1_rename.addFsRule(0, "/abi1/dest", kFsAbi1Mask);
    const PolicyDecision abi1_cross = abi1_rename.checkRename(
        "/abi1/source/file", "/abi1/dest/file");
    CHECK(!abi1_cross.allowed);
    CHECK_EQ(abi1_cross.code, std::string("EXDEV"));
}

void testSymlinkEscape() {
    std::cout << "[test] symlink escape interception\n";

    LandlockEngine engine;
    VirtualFileSystem& filesystem = engine.filesystem();
    filesystem.createDirectory("/sandbox/root/allowed");
    filesystem.createDirectory("/outside");
    filesystem.createFile("/sandbox/root/allowed/inside.txt");
    filesystem.createFile("/outside/secret.txt");
    filesystem.createSymlink(
        "/sandbox/root/allowed/escape-link", "/outside/secret.txt");
    filesystem.createSymlink(
        "/sandbox/root/allowed/inside-link",
        "/sandbox/root/allowed/inside.txt");

    engine.addDomain(makeDomainConfig(
        5, kFsAbi5Mask, 0, "controlled-root"));
    engine.addFsRule(
        0, "/sandbox/root/allowed",
        kFsReadFile | kFsReadDir | kFsExecute, "controlled root only");

    const PolicyDecision escaped = engine.checkFsPath(
        "/sandbox/root/allowed/escape-link", kFsReadFile);
    CHECK(!escaped.allowed);
    CHECK(escaped.blocking_domain.has_value());
    CHECK_EQ(escaped.blocking_domain.value(), std::size_t{0});
    CHECK(decisionContains(escaped, "/outside/secret.txt"));

    const PolicyDecision outside_direct =
        engine.checkFsPath("/outside/secret.txt", kFsReadFile);
    CHECK(!outside_direct.allowed);

    const PolicyDecision inside_file = engine.checkFsPath(
        "/sandbox/root/allowed/inside.txt", kFsReadFile);
    CHECK(inside_file.allowed);

    const PolicyDecision inside_link = engine.checkFsPath(
        "/sandbox/root/allowed/inside-link", kFsReadFile);
    CHECK(inside_link.allowed);
    CHECK(decisionContains(inside_link, "/sandbox/root/allowed/inside.txt"));
}

void testTcpWhitelistAndAbiBoundary() {
    std::cout << "[test] TCP port whitelist and ABI boundary\n";

    LandlockEngine network;
    network.addDomain(makeDomainConfig(
        5, 0, kNetKnownMask, "tcp-whitelist"));
    network.addTcpRule(0, kNetBindTcp, 8080, "application");
    network.addTcpRule(0, kNetBindTcp, 443, "https");
    network.addTcpRule(0, kNetConnectTcp, 443, "https outbound");
    network.addTcpRule(0, kNetConnectTcp, 53, "dns");

    CHECK(network.checkTcpBind(8080).allowed);
    CHECK(network.checkTcpBind(443).allowed);
    const PolicyDecision ssh_bind = network.checkTcpBind(22);
    CHECK(!ssh_bind.allowed);
    CHECK(ssh_bind.blocking_domain.has_value());
    CHECK_EQ(ssh_bind.blocking_domain.value(), std::size_t{0});
    CHECK_EQ(ssh_bind.missing_fs, kNetBindTcp);

    CHECK(network.checkTcpConnect(443).allowed);
    CHECK(network.checkTcpConnect(53).allowed);
    const PolicyDecision ssh_connect = network.checkTcpConnect(22);
    CHECK(!ssh_connect.allowed);
    CHECK_EQ(ssh_connect.missing_fs, kNetConnectTcp);
    CHECK(!network.checkTcpConnect(8080).allowed);

    LandlockEngine abi4_network;
    abi4_network.addDomain(makeDomainConfig(
        4, kFsAbi4Mask, kNetKnownMask, "abi4-tcp"));
    abi4_network.addTcpRule(0, kNetBindTcp, 80, "http");
    CHECK(abi4_network.checkTcpBind(80).allowed);
    CHECK(!abi4_network.checkTcpBind(8080).allowed);

    LandlockEngine abi3_with_network_request;
    abi3_with_network_request.addDomain(makeDomainConfig(
        3, kFsAbi3Mask, kNetKnownMask, "abi3-no-tcp"));
    CHECK_EQ(
        abi3_with_network_request.domain(0).handledNet(),
        std::uint64_t{0});
    const PolicyDecision degraded_bind =
        abi3_with_network_request.checkTcpBind(22);
    CHECK(degraded_bind.allowed);
    CHECK(!degraded_bind.managed);
}

void testEveryFsAccessBit() {
    std::cout << "[test] every ABI v1-v5 filesystem bit\n";

    LandlockEngine engine;
    VirtualFileSystem& filesystem = engine.filesystem();
    filesystem.createDirectory("/devices");
    filesystem.createFile(
        "/devices/zero", NodeKind::CharacterDevice);
    engine.addDomain(makeDomainConfig(5, kFsAbi5Mask, 0, "all-fs"));
    engine.addFsRule(0, "/devices", kFsAbi5Mask, "all filesystem rights");

    for (int bit = 0; bit < 16; ++bit) {
        const std::uint64_t access = std::uint64_t{1} << bit;
        const PolicyDecision decision =
            engine.checkFsPath("/devices/zero", access);
        CHECK(decision.allowed);
        if (!decision.allowed) {
            std::cerr << "bit " << bit << " name=" << fsAccessNames(access)
                      << " reason=" << decision.reason << '\n';
        }
    }

    const PolicyDecision ioctl =
        engine.checkFsPath("/devices/zero", kFsIoctlDev);
    CHECK(ioctl.allowed);
}

} // namespace

int main() {
    testAbiMasksAndReservedBits();
    testThreeLayerIntersection();
    testRenamePrivilegeEscalationBlocked();
    testSafeRenameSubsetAndReferBoundaries();
    testSymlinkEscape();
    testTcpWhitelistAndAbiBoundary();
    testEveryFsAccessBit();

    std::cout << "landlock engine unit checks: " << g_check_count
              << ", failures: " << g_failure_count << '\n';
    return g_failure_count == 0 ? 0 : 1;
}
