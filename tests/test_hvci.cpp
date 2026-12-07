#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace vtl;
using namespace vtl_test;

// SHA-256 标准向量，确认签名摘要原语正确。
VTL_TEST(HvciLifecycle, Sha256KnownVectors) {
    CHECK_EQ(toHex(sha256(std::vector<uint8_t>{})),
             std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    const std::vector<uint8_t> abc = {'a', 'b', 'c'};
    CHECK_EQ(toHex(sha256(abc)),
             std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
}

// HVCI 开启时，任何修改路径都不得产生 VTL0 可写 + 内核可执行组合。
VTL_TEST(HvciLifecycle, WxCombinationAlwaysRejected) {
    VtlMemoryCore core = makeCore(true);
    const uint64_t gpa = 0x1000;
    CHECK(core.map4K(gpa, kPermsReadWrite, kPermsReadWrite).ok());

    const PagePerms forbidden = perms(true, true, false, true);
    Status byVtl0 = core.modifyPermissions(Caller::Vtl0, gpa,
                                            PageSize::Size4K, TargetVtl::Vtl0,
                                            forbidden);
    CHECK(!byVtl0.ok());
    CHECK_EQ(byVtl0.code(), ErrorCode::HvciWxViolation);

    // 高信任调用方同样受 HVCI 不变量约束。
    Status byVtl1 = core.modifyPermissions(Caller::Vtl1, gpa,
                                           PageSize::Size4K, TargetVtl::Vtl0,
                                           forbidden);
    CHECK_EQ(byVtl1.code(), ErrorCode::HvciWxViolation);

    std::optional<FrameState> frame = core.frameAt(gpa);
    CHECK(frame.has_value());
    CHECK_EQ(frame->vtl0.write, true);
    CHECK_EQ(frame->vtl0.kernelExecute, false);
    CHECK(core.auditHvciInvariants().empty());
}

// 完整严格生命周期：签名校验 -> 进入 KX 态 -> 禁止直接回退 ->
// 撤销 -> 未刷 TLB 拒绝恢复 -> TLB 刷新 -> 恢复可写。
VTL_TEST(HvciLifecycle, SignedExecRevokeFlushRestore) {
    VtlMemoryCore core = makeCore(true);
    const uint64_t gpa = 0x3000;
    CHECK(core.map4K(gpa, kPermsReadWrite, kPermsKernelCode).ok());

    const std::vector<uint8_t> code = makeCodeBytes(0x5A, 256);
    const Sha256Digest goodDigest = sha256(code);

    // 摘要与代码完全匹配，但尚未进入可信 CI 策略
    // -> SignatureNotTrusted（区别于摘要不匹配的 SignatureInvalid）。
    Status untrusted = core.authorizeKernelExec(gpa, code, goodDigest);
    CHECK(!untrusted.ok());
    CHECK_EQ(untrusted.code(), ErrorCode::SignatureNotTrusted);
    CHECK_EQ(core.frameAt(gpa)->hvci, HvciState::Writable);

    core.trustSignatureDigest(goodDigest);

    // 代码被篡改：摘要不匹配 -> SignatureInvalid。
    std::vector<uint8_t> tampered = code;
    tampered[10] = static_cast<uint8_t>(tampered[10] ^ 0xFFU);
    Status tamperedResult = core.authorizeKernelExec(gpa, tampered, goodDigest);
    CHECK_EQ(tamperedResult.code(), ErrorCode::SignatureInvalid);
    CHECK_EQ(core.frameAt(gpa)->hvci, HvciState::Writable);

    // 合法签名 + 可信摘要 -> 原子进入内核可执行态并清除写位。
    Status authorized = core.authorizeKernelExec(gpa, code, goodDigest);
    CHECK(authorized.ok());
    FrameState execFrame = *core.frameAt(gpa);
    CHECK_EQ(execFrame.hvci, HvciState::ExecAuthorized);
    CHECK_EQ(execFrame.vtl0.kernelExecute, true);
    CHECK_EQ(execFrame.vtl0.write, false);
    CHECK(core.checkAccess(gpa, Vtl::Vtl0, Access::KernelExecute).value());
    CHECK(!core.checkAccess(gpa, Vtl::Vtl0, Access::Write).value());

    // 未撤销前，任何直接回退可写的尝试都被锁死。
    CHECK_EQ(core.restoreWritable(gpa).code(), ErrorCode::HvciExecLocked);
    CHECK_EQ(core.modifyPermissions(Caller::Vtl0, gpa, PageSize::Size4K,
                                    TargetVtl::Vtl0, kPermsReadWrite)
                 .code(),
             ErrorCode::HvciExecLocked);

    // 撤销执行授权：进入 Revoked，标记 TLB 待刷新。
    CHECK(core.revokeKernelExec(gpa).ok());
    FrameState revokedFrame = *core.frameAt(gpa);
    CHECK_EQ(revokedFrame.hvci, HvciState::Revoked);
    CHECK_EQ(revokedFrame.vtl0.kernelExecute, false);
    CHECK(revokedFrame.flushPending);
    CHECK(core.tlbFlushPending(gpa));

    // 撤销后未刷新 TLB，禁止恢复可写（专用路径与通用改权路径均拦截）。
    CHECK_EQ(core.restoreWritable(gpa).code(), ErrorCode::TlbFlushRequired);
    CHECK_EQ(core.modifyPermissions(Caller::Vtl0, gpa, PageSize::Size4K,
                                    TargetVtl::Vtl0, kPermsReadWrite)
                 .code(),
             ErrorCode::TlbFlushRequired);

    // 显式 TLB 刷新后，通用改权仍不能绕过生命周期协议。
    CHECK(core.flushTlb(gpa).ok());
    CHECK(!core.tlbFlushPending(gpa));
    CHECK_EQ(core.modifyPermissions(Caller::Vtl0, gpa, PageSize::Size4K,
                                    TargetVtl::Vtl0, kPermsReadWrite)
                 .code(),
             ErrorCode::HvciExecLocked);

    // 经 restoreWritable 正式回到可写态。
    CHECK(core.restoreWritable(gpa).ok());
    FrameState writableFrame = *core.frameAt(gpa);
    CHECK_EQ(writableFrame.hvci, HvciState::Writable);
    CHECK_EQ(writableFrame.vtl0.write, true);
    CHECK_EQ(writableFrame.vtl0.kernelExecute, false);
    CHECK(core.checkAccess(gpa, Vtl::Vtl0, Access::Write).value());
    CHECK(!core.checkAccess(gpa, Vtl::Vtl0, Access::KernelExecute).value());

    CHECK(core.auditHvciInvariants().empty());
    CHECK(!core.eventsOf(EventKind::KernelExecAuthorized).empty());
    CHECK(!core.eventsOf(EventKind::KernelExecRevoked).empty());
    CHECK(!core.eventsOf(EventKind::TlbFlushed).empty());
    CHECK(!core.eventsOf(EventKind::WritableRestored).empty());
}

// 全局 TLB 刷新同样满足撤销后的恢复前置条件；生命周期可闭环重入。
VTL_TEST(HvciLifecycle, GlobalFlushAndReauthorize) {
    VtlMemoryCore core = makeCore(true);
    const uint64_t gpa = 0x4000;
    CHECK(core.map4K(gpa, kPermsReadWrite, kPermsKernelCode).ok());

    const std::vector<uint8_t> code = makeCodeBytes(0x11, 64);
    const Sha256Digest digest = sha256(code);
    core.trustSignatureDigest(digest);

    CHECK(core.authorizeKernelExec(gpa, code, digest).ok());
    CHECK(core.revokeKernelExec(gpa).ok());
    CHECK(core.flushTlbAll().ok());
    CHECK(!core.tlbFlushPending(gpa));
    CHECK(core.restoreWritable(gpa).ok());

    // 回到 Writable 后允许用新签名镜像再次进入内核可执行态。
    const std::vector<uint8_t> newCode = makeCodeBytes(0x22, 128);
    const Sha256Digest newDigest = sha256(newCode);
    core.trustSignatureDigest(newDigest);
    CHECK(core.authorizeKernelExec(gpa, newCode, newDigest).ok());
    CHECK_EQ(core.frameAt(gpa)->hvci, HvciState::ExecAuthorized);
    CHECK(core.auditHvciInvariants().empty());
}

// HVCI 关闭时不强制 W^X；审计器在重新启用后能发现既存违规状态。
VTL_TEST(HvciLifecycle, DisabledModeAndAuditor) {
    VtlMemoryCore relaxed = makeCore(false);
    const uint64_t gpa = 0x5000;
    CHECK(relaxed.map4K(gpa, kPermsReadWrite, kPermsReadWrite).ok());
    CHECK(relaxed.modifyPermissions(Caller::Vtl0, gpa, PageSize::Size4K,
                                   TargetVtl::Vtl0, kPermsAll)
              .ok());
    CHECK(relaxed.auditHvciInvariants().empty());

    relaxed.setHvciEnabled(true);
    std::vector<InvariantViolation> violations =
        relaxed.auditHvciInvariants();
    CHECK_EQ(violations.size(), 1U);
    CHECK_EQ(violations.front().gpa, gpa);
    CHECK_EQ(violations.front().rule, std::string("HVCI-W^X"));

    // 启用后再次尝试 W+KX 被拦截。
    CHECK_EQ(relaxed.modifyPermissions(Caller::Vtl0, gpa, PageSize::Size4K,
                                      TargetVtl::Vtl0, kPermsAll)
                 .code(),
             ErrorCode::HvciWxViolation);
}
