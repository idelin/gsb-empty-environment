// DevAPC 宿主模型接入示例：上电配置 -> 锁止 -> 总线攻击裁决 -> 违例审计。
// 直接编译：
//   clang++ -std=c++17 -Iinclude examples/demo.cpp src/devapc.cpp -o devapc_demo

#include "devapc/devapc.hpp"

#include <cstdio>

using namespace devapc;

namespace {

void printVerdict(const DevApcEngine& engine, const char* label,
                  const ArbitrationResult& result) {
    if (result.allowed) {
        std::printf("  [ALLOW] %-42s\n", label);
        return;
    }
    const ViolationRecord& v = result.violation;
    std::printf("  [DENY ] %-42s reason=%-20s addr=0x%016llx master=%u "
                "bound_dom=%u secure=%d\n",
                label, violationReasonName(result.reason),
                static_cast<unsigned long long>(v.address), v.master_id,
                static_cast<unsigned>(v.bound_dom),
                v.bound_secure ? 1 : 0);
    (void)engine;
}

} // namespace

int main() {
    std::printf("=== MediaTek DevAPC multi-domain access matrix demo ===\n");

    DevApcEngine apc;

    // 1) 主控域分配表 MAS_DOM / MAS_SEC_ATTR（真实绑定）
    apc.setMasterDomain(MAS_ID_AP_NS, DOM_ID_AP);
    apc.setMasterSecure(MAS_ID_AP_NS, false); // AP 普通世界
    apc.setMasterDomain(MAS_ID_TEE, DOM_ID_TEE);
    apc.setMasterSecure(MAS_ID_TEE, true);    // TEE 安全主控
    apc.setMasterDomain(MAS_ID_DMA, DOM_ID_DMA);
    apc.setMasterSecure(MAS_ID_DMA, true);    // 安全 DMA

    // 2) 从属外设窗口 + 二维权限矩阵
    SlaveWindowConfig secure_engine;
    secure_engine.name = "SEC_ENGINE";
    secure_engine.base = 0x20000000ULL;
    secure_engine.size = 0x1000;
    secure_engine.perm.fill(FORBIDDEN);
    secure_engine.perm[DOM_ID_AP] = SEC_RW_ONLY; // 仅安全侧（AP 安全态才可）
    secure_engine.perm[DOM_ID_TEE] = SEC_RW_ONLY;
    apc.addSlaveWindow(secure_engine);

    apc.addSlaveWindow("UART_NS", 0x30000000ULL, 0x1000, NO_PROTECTION);
    apc.addSlaveWindow("SEC_RW_NS_R_PERIPH", 0x40000000ULL, 0x2000, SEC_RW_NS_R);
    apc.addSlaveWindow("DMA_REGION", 0x50000000ULL, 0x10000, SEC_RW_ONLY);

    // 3) 一次性锁止配置（安全启动完成后）
    apc.lockDom(CallerSecurity::SecureSide);
    apc.lockApc(CallerSecurity::SecureSide);
    std::printf("locks: DOM_LOCK=%d APC_LOCK=%d\n", apc.domLockLocked(),
                apc.apcLockLocked());
    std::printf("post-lock reprogram attempt (secure caller): %s\n",
                configStatusName(apc.setPermission(DOM_ID_AP, 0, NO_PROTECTION)));

    std::printf("\n-- bus transactions --\n");

    // AP 普通世界访问开放 UART：放行
    printVerdict(apc, "AP_NS read UART_NS",
                  apc.arbitrateMaster(MAS_ID_AP_NS, 0x30000000ULL, 16, false));

    // AP 普通世界读写 SEC_RW_ONLY 安全引擎：拦截
    printVerdict(apc, "AP_NS read SEC_ENGINE",
                  apc.arbitrateMaster(MAS_ID_AP_NS, 0x20000000ULL, 4, false));
    printVerdict(apc, "AP_NS write SEC_ENGINE",
                  apc.arbitrateMaster(MAS_ID_AP_NS, 0x20000004ULL, 4, true));

    // TEE 安全主控访问安全引擎：放行
    printVerdict(apc, "TEE secure R/W SEC_ENGINE",
                  apc.arbitrateMaster(MAS_ID_TEE, 0x20000000ULL, 8, true));

    // SEC_RW_NS_R 外设：NS 读放行、NS 写拦截
    printVerdict(apc, "AP_NS read SEC_RW_NS_R_PERIPH",
                  apc.arbitrateMaster(MAS_ID_AP_NS, 0x40000000ULL, 32, false));
    printVerdict(apc, "AP_NS write SEC_RW_NS_R_PERIPH",
                  apc.arbitrateMaster(MAS_ID_AP_NS, 0x40000010ULL, 32, true));

    // 伪造 DOM_ID：AP_NS 谎称 TEE 安全域
    printVerdict(apc, "AP_NS spoofed as TEE/secure -> SEC_ENGINE",
                  apc.arbitrate(BusTransaction::spoofed(
                      MAS_ID_AP_NS, DOM_ID_TEE, true, 0x20000000ULL, 4, true)));

    // 跨 UART 窗口边界的突发：整笔阻断，首次坏字节在边界 0x30001000
    printVerdict(apc, "burst crossing UART window boundary",
                  apc.arbitrateMaster(MAS_ID_AP_NS, 0x30000F80ULL, 0x100, true));

    // 越界/未映射
    printVerdict(apc, "access unmapped address",
                  apc.arbitrateMaster(MAS_ID_AP_NS, 0x90000000ULL, 8, false));

    std::printf("\n-- violation status / audit --\n");
    std::printf("VIO_STA=0x%08x  total violations=%llu\n", apc.vioSta(),
                static_cast<unsigned long long>(apc.violationCount()));
    if (const ViolationRecord* first = apc.firstViolation()) {
        std::printf("VIO_DBG first: seq=%llu reason=%s addr=0x%016llx "
                    "master=%u dom=%u\n",
                    static_cast<unsigned long long>(first->sequence),
                    violationReasonName(first->reason),
                    static_cast<unsigned long long>(first->address),
                    first->master_id, static_cast<unsigned>(first->bound_dom));
    }
    std::printf("audit entries:\n");
    for (const ViolationRecord& record : apc.auditLog()) {
        std::printf("  #%llu %-20s addr=0x%016llx master=%u dom=%u write=%d\n",
                    static_cast<unsigned long long>(record.sequence),
                    violationReasonName(record.reason),
                    static_cast<unsigned long long>(record.address),
                    record.master_id, static_cast<unsigned>(record.bound_dom),
                    record.is_write ? 1 : 0);
    }

    std::printf("\nDone. Locks remain set until systemReset().\n");
    return 0;
}
