// DevAPC 建模库单元测试：零第三方依赖，自带极简注册式断言框架。
// 构建：见 CMakeLists.txt（devapc_tests / ctest），或直接
//   clang++ -std=c++17 -Wall -Wextra -Iinclude \
//     tests/test_devapc.cpp src/devapc.cpp -o devapc_tests

#include "devapc/devapc.hpp"

#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>

using namespace devapc;

namespace testfw {

struct TestEntry {
    const char* name;
    void (*fn)();
};

std::vector<TestEntry>& registry() {
    static std::vector<TestEntry> entries;
    return entries;
}

int& check_count() {
    static int count = 0;
    return count;
}

int& failure_count() {
    static int failures = 0;
    return failures;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) {
        registry().push_back({name, fn});
    }
};

} // namespace testfw

#define DEVAPC_TEST(name)                                                          \
    static void name();                                                            \
    static ::testfw::Registrar registrar_##name(#name,                            \
                                               static_cast<void (*)()>(name));    \
    static void name()

#define CHECK(cond)                                                                 \
    do {                                                                            \
        ++::testfw::check_count();                                                  \
        if (!(cond)) {                                                              \
            ++::testfw::failure_count();                                            \
            std::printf("  [FAIL] %s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond);  \
        }                                                                           \
    } while (0)

#define CHECK_EQ(a, b) CHECK((a) == (b))
#define CHECK_NE(a, b) CHECK((a) != (b))

// 构造标准矩阵场景：
//   master 0 = AP 普通世界  (DOM 0, NS)
//   master 2 = TEE         (DOM 1, Secure)
//   master 3 = 基带        (DOM 2, NS)
// 窗口（slave 索引自动分配为 0..3）：
//   W_SEC  0x00010000/0x1000  DOM0/DOM1 = SEC_RW_ONLY
//   W_NSR  0x00020000/0x1000  DOM0/DOM1 = SEC_RW_NS_R
//   W_FORB 0x00030000/0x1000  全部 FORBIDDEN
//   W_OPEN 0x00040000/0x1000  全部 NO_PROTECTION
static DevApcEngine build_matrix_engine() {
    DevApcEngine engine;
    CHECK_EQ(engine.setMasterDomain(MAS_ID_AP_NS, DOM_ID_AP), ConfigStatus::Ok);
    CHECK_EQ(engine.setMasterSecure(MAS_ID_AP_NS, false), ConfigStatus::Ok);
    CHECK_EQ(engine.setMasterDomain(MAS_ID_TEE, DOM_ID_TEE), ConfigStatus::Ok);
    CHECK_EQ(engine.setMasterSecure(MAS_ID_TEE, true), ConfigStatus::Ok);
    CHECK_EQ(engine.setMasterDomain(MAS_ID_MODEM, DOM_ID_MODEM), ConfigStatus::Ok);
    CHECK_EQ(engine.setMasterSecure(MAS_ID_MODEM, false), ConfigStatus::Ok);

    CHECK_EQ(engine.addSlaveWindow("W_SEC", 0x00010000ULL, 0x1000, NO_PROTECTION),
             ConfigStatus::Ok);
    CHECK_EQ(engine.addSlaveWindow("W_NSR", 0x00020000ULL, 0x1000, NO_PROTECTION),
             ConfigStatus::Ok);
    CHECK_EQ(engine.addSlaveWindow("W_FORB", 0x00030000ULL, 0x1000, FORBIDDEN),
             ConfigStatus::Ok);
    CHECK_EQ(engine.addSlaveWindow("W_OPEN", 0x00040000ULL, 0x1000, NO_PROTECTION),
             ConfigStatus::Ok);

    CHECK_EQ(engine.setPermission(DOM_ID_AP, 0, SEC_RW_ONLY), ConfigStatus::Ok);
    CHECK_EQ(engine.setPermission(DOM_ID_TEE, 0, SEC_RW_ONLY), ConfigStatus::Ok);
    CHECK_EQ(engine.setPermission(DOM_ID_AP, 1, SEC_RW_NS_R), ConfigStatus::Ok);
    CHECK_EQ(engine.setPermission(DOM_ID_TEE, 1, SEC_RW_NS_R), ConfigStatus::Ok);
    return engine;
}

// ---------------------------------------------------------------------------
// 1. 2-bit 位域紧密打包
// ---------------------------------------------------------------------------

DEVAPC_TEST(test_bitfield_packing_layout) {
    std::array<ApcPermission, SLAVES_PER_APC_REG> fields{};

    fields[0] = NO_PROTECTION; // bits[1:0]   = 00
    fields[1] = SEC_RW_ONLY;  // bits[3:2]   = 01 -> 0x04
    fields[2] = SEC_RW_NS_R; // bits[5:4]   = 10 -> 0x20
    fields[3] = FORBIDDEN;    // bits[7:6]   = 11 -> 0xC0
    CHECK_EQ(packApcWord(fields), 0x000000E4u);

    fields.fill(NO_PROTECTION);
    fields[15] = FORBIDDEN; // 最高 2 位
    CHECK_EQ(packApcWord(fields), 0xC0000000u);

    fields.fill(NO_PROTECTION);
    fields[0] = SEC_RW_ONLY;
    CHECK_EQ(packApcWord(fields), 0x00000001u);

    fields.fill(FORBIDDEN);
    CHECK_EQ(packApcWord(fields), 0xFFFFFFFFu);

    fields.fill(NO_PROTECTION);
    CHECK_EQ(packApcWord(fields), 0x00000000u);

    // 每槽循环四种编码，逐位校验紧邻打包且可往返。
    for (uint32_t i = 0; i < SLAVES_PER_APC_REG; ++i) {
        fields[i] = static_cast<ApcPermission>(i & 0x3u);
    }
    const uint32_t word = packApcWord(fields);
    for (uint32_t i = 0; i < SLAVES_PER_APC_REG; ++i) {
        CHECK_EQ((word >> (2u * i)) & 0x3u, static_cast<uint32_t>(i & 0x3u));
    }

    std::array<ApcPermission, SLAVES_PER_APC_REG> decoded{};
    unpackApcWord(word, decoded);
    for (uint32_t i = 0; i < SLAVES_PER_APC_REG; ++i) {
        CHECK_EQ(static_cast<uint32_t>(decoded[i]),
                 static_cast<uint32_t>(fields[i]));
    }

    unpackApcWord(0xE4u, decoded);
    CHECK_EQ(static_cast<uint32_t>(decoded[0]), 0u);
    CHECK_EQ(static_cast<uint32_t>(decoded[1]), 1u);
    CHECK_EQ(static_cast<uint32_t>(decoded[2]), 2u);
    CHECK_EQ(static_cast<uint32_t>(decoded[3]), 3u);
}

// ---------------------------------------------------------------------------
// 2. 四档权限 × 安全态 × 读写方向真值表
// ---------------------------------------------------------------------------

DEVAPC_TEST(test_permission_truth_table) {
    // 索引：[权限编码][安全态(0=NS,1=Secure)][方向(0=读,1=写)]
    const bool expected[4][2][2] = {
        // NO_PROTECTION：全部放行
        {{true, true}, {true, true}},
        // SEC_RW_ONLY：仅安全侧 R/W
        {{false, false}, {true, true}},
        // SEC_RW_NS_R：安全 R/W；NS 只读
        {{true, false}, {true, true}},
        // FORBIDDEN：全拒
        {{false, false}, {false, false}},
    };
    for (uint32_t perm = 0; perm < 4; ++perm) {
        for (uint32_t secure = 0; secure < 2; ++secure) {
            for (uint32_t write = 0; write < 2; ++write) {
                CHECK_EQ(permissionAllows(static_cast<ApcPermission>(perm),
                                          secure != 0, write != 0),
                         expected[perm][secure][write]);
            }
        }
    }

    // 题目点名的三类拦截语义
    CHECK(!permissionAllows(SEC_RW_NS_R, /*secure=*/false, /*write=*/true));  // NS 写
    CHECK(permissionAllows(SEC_RW_NS_R, false, false));                      // NS 读放行
    CHECK(!permissionAllows(SEC_RW_ONLY, false, false));                     // NS 读
    CHECK(!permissionAllows(SEC_RW_ONLY, false, true));                      // NS 写
    CHECK(permissionAllows(SEC_RW_ONLY, true, true));                        // 安全写放行
    CHECK(!permissionAllows(FORBIDDEN, true, false));                        // 安全读也禁
}

// ---------------------------------------------------------------------------
// 3. APC 寄存器文件映射与读写解包
// ---------------------------------------------------------------------------

DEVAPC_TEST(test_apc_register_file_roundtrip) {
    DevApcEngine engine;

    CHECK_EQ(engine.setPermission(2, 10, SEC_RW_NS_R), ConfigStatus::Ok);
    // slave 10 位于 group 0 的 field 10 -> bits[21:20] = 2
    CHECK_EQ(engine.apcRegisterWord(2, 0), 0x00200000u);
    CHECK_EQ(engine.readRegister(REG_APC_BASE + 4u * (2u * 4u + 0u)), 0x00200000u);

    // 经 MMIO 寄存器写入任意字，矩阵逐字段解包
    const uint32_t offset = REG_APC_BASE + 4u * (1u * 4u + 2u); // dom1 group2
    CHECK_EQ(engine.writeRegister(offset, 0xCAFEBABEu,
                                  CallerSecurity::NonSecureSide),
             ConfigStatus::Ok);
    CHECK_EQ(engine.readRegister(offset), 0xCAFEBABEu);
    for (uint32_t j = 0; j < SLAVES_PER_APC_REG; ++j) {
        const ApcPermission got = engine.permission(1, 2u * 16u + j);
        CHECK_EQ(static_cast<uint32_t>(got), (0xCAFEBABEu >> (2u * j)) & 0x3u);
    }

    // 最高地址映射：dom15 group3 -> offset 0x1FC
    const uint32_t top_offset = REG_APC_BASE + 4u * (15u * 4u + 3u);
    CHECK_EQ(top_offset, 0x000001FCu);
    CHECK_EQ(engine.writeApcRegister(15, 3, 0x55555555u), ConfigStatus::Ok);
    CHECK_EQ(engine.readRegister(top_offset), 0x55555555u);
    CHECK_EQ(engine.readRegister(REG_APC_END - 4u), 0x55555555u);

    // 非 32 位对齐的 APC 偏移不支持
    CHECK_EQ(engine.writeRegister(REG_APC_BASE + 1u, 0x1234u),
             ConfigStatus::UnknownRegister);

    // 参数越界
    CHECK_EQ(engine.writeApcRegister(16, 0, 0), ConfigStatus::InvalidDomain);
    CHECK_EQ(engine.writeApcRegister(0, 4, 0), ConfigStatus::InvalidArgument);
    CHECK_EQ(engine.setPermission(16, 0, NO_PROTECTION), ConfigStatus::InvalidDomain);
    CHECK_EQ(engine.setPermission(0, 64, NO_PROTECTION), ConfigStatus::InvalidSlave);
}

// ---------------------------------------------------------------------------
// 4. MAS_DOM / MAS_SEC_ATTR 寄存器打包
// ---------------------------------------------------------------------------

DEVAPC_TEST(test_mas_table_packing) {
    DevApcEngine engine;
    // MAS_DOM_0：8 个 nibble 依次为 master0..7 的 DOM_ID
    // word = nibble0=4 | nibble1=3<<4 | nibble2=2<<8 | nibble3=1<<12
    CHECK_EQ(engine.writeRegister(REG_MAS_DOM_0, 0x00001234u), ConfigStatus::Ok);
    CHECK_EQ(engine.readRegister(REG_MAS_DOM_0), 0x00001234u);
    CHECK_EQ(engine.masterBinding(0).dom, 4u);
    CHECK_EQ(engine.masterBinding(1).dom, 3u);
    CHECK_EQ(engine.masterBinding(2).dom, 2u);
    CHECK_EQ(engine.masterBinding(3).dom, 1u);
    CHECK_EQ(engine.masterBinding(7).dom, 0u);

    CHECK_EQ(engine.writeRegister(REG_MAS_DOM_1, 0x0Fu), ConfigStatus::Ok); // master8 dom=15
    CHECK_EQ(engine.masterBinding(8).dom, 15u);

    // MAS_SEC_ATTR：bit i
    CHECK_EQ(engine.writeRegister(REG_MAS_SEC_ATTR, 0b0000000000000101u),
             ConfigStatus::Ok);
    CHECK(engine.masterBinding(0).secure);
    CHECK(!engine.masterBinding(1).secure);
    CHECK(engine.masterBinding(2).secure);
    CHECK_EQ(engine.readRegister(REG_MAS_SEC_ATTR), 0x00000005u);

    // 保留位
    CHECK_EQ(engine.writeRegister(REG_MAS_SEC_ATTR, 0x00010000u),
             ConfigStatus::ReservedBits);
}

// ---------------------------------------------------------------------------
// 5. 地址窗口校验：重叠 / 回绕 / 零长 / 容量 / 槽位冲突
// ---------------------------------------------------------------------------

DEVAPC_TEST(test_window_validation) {
    DevApcEngine engine;
    CHECK_EQ(engine.addSlaveWindow("a", 0x1000ULL, 0x1000), ConfigStatus::Ok); // [1000,2000)
    CHECK_EQ(engine.addSlaveWindow("adjacent", 0x2000ULL, 0x1000), ConfigStatus::Ok); // [2000,3000)

    CHECK_EQ(engine.addSlaveWindow("overlap-partial", 0x1800ULL, 0x1000),
             ConfigStatus::WindowOverlap);
    CHECK_EQ(engine.addSlaveWindow("overlap-contained", 0x1000ULL, 0x100),
             ConfigStatus::WindowOverlap);
    CHECK_EQ(engine.addSlaveWindow("overlap-cross", 0x1F00ULL, 0x200),
             ConfigStatus::WindowOverlap);
    CHECK_EQ(engine.addSlaveWindow("zero-size", 0x3000ULL, 0),
             ConfigStatus::WindowZeroSize);
    CHECK_EQ(engine.addSlaveWindow("wrap-top", 0xFFFFFFFFFFFFFFF0ULL, 0x20),
             ConfigStatus::WindowWrap);
    CHECK_EQ(engine.addSlaveWindow("wrap-max", UINT64_MAX, 1),
             ConfigStatus::WindowWrap);
    CHECK_EQ(engine.windows().size(), 2u); // 所有失败写入均未落地

    // 边界相接合法；恰好覆盖到 UINT64_MAX 的窗口合法
    DevApcEngine wide;
    CHECK_EQ(wide.addSlaveWindow("full64", 0, UINT64_MAX), ConfigStatus::Ok);
    CHECK_EQ(wide.addSlaveWindow("near-top", 0xFFFFFFFFFFFFF000ULL, 0x0F00),
             ConfigStatus::WindowOverlap); // 与 full64 重叠
    DevApcEngine top;
    CHECK_EQ(top.addSlaveWindow("top-end", 0xFFFFFFFFFFFFF000ULL, 0x0F00),
             ConfigStatus::Ok); // end == UINT64_MAX，不回绕

    // setWindowRange 同样校验重叠且失败时保持原区间
    CHECK_EQ(engine.setWindowRange(0, 0x1F00ULL, 0x100), ConfigStatus::Ok); // [1F00,2000) 与 b 相接
    CHECK_EQ(engine.setWindowRange(0, 0x1F00ULL, 0x200), ConfigStatus::WindowOverlap);
    CHECK_EQ(engine.windows()[0].base, 0x1F00ULL);
    CHECK_EQ(engine.windows()[0].size, 0x100u);
    CHECK_EQ(engine.setWindowRange(0, 0x1000ULL, 0), ConfigStatus::WindowZeroSize);
    CHECK_EQ(engine.setWindowRange(99, 0x1000ULL, 0x100), ConfigStatus::InvalidSlave);

    // 显式槽位与自动分配
    DevApcEngine slots;
    SlaveWindowConfig cfg;
    cfg.name = "explicit5";
    cfg.base = 0x100000ULL;
    cfg.size = 0x1000;
    cfg.slave_index = 5;
    CHECK_EQ(slots.addSlaveWindow(cfg), ConfigStatus::Ok);
    CHECK_EQ(slots.addSlaveWindow(cfg), ConfigStatus::SlaveIndexInUse);
    cfg.slave_index = SLAVE_CAPACITY;
    CHECK_EQ(slots.addSlaveWindow(cfg), ConfigStatus::InvalidSlave);

    // 容量上限 64
    DevApcEngine capacity;
    for (uint32_t i = 0; i < SLAVE_CAPACITY; ++i) {
        CHECK_EQ(capacity.addSlaveWindow("w", static_cast<uint64_t>(i) * 0x10000ULL,
                                         0x1000),
                 ConfigStatus::Ok);
    }
    CHECK_EQ(capacity.windows().size(), SLAVE_CAPACITY);
    CHECK_EQ(capacity.addSlaveWindow("overflow", 0x100000000ULL, 0x1000),
             ConfigStatus::TooManySlaves);
}

// ---------------------------------------------------------------------------
// 6. DOM_LOCK 不可逆锁止（安全/非安全侧均阻断，仅复位可解）
// ---------------------------------------------------------------------------

DEVAPC_TEST(test_dom_lock_irreversible) {
    DevApcEngine engine;
    CHECK_EQ(engine.setMasterDomain(MAS_ID_AP_NS, DOM_ID_AP), ConfigStatus::Ok);
    CHECK_EQ(engine.setMasterSecure(MAS_ID_AP_NS, false), ConfigStatus::Ok);
    CHECK_EQ(engine.setMasterDomain(MAS_ID_TEE, DOM_ID_TEE), ConfigStatus::Ok); // master2 -> dom1
    CHECK_EQ(engine.setMasterSecure(MAS_ID_TEE, true), ConfigStatus::Ok);
    CHECK_EQ(engine.readRegister(REG_MAS_DOM_0), 0x00000100u); // nibble2 = 1
    CHECK_EQ(engine.readRegister(REG_MAS_SEC_ATTR), 0x00000004u); // bit2

    // 锁寄存器保留位校验：带保留位的写不得置锁
    CHECK_EQ(engine.writeRegister(REG_DOM_LOCK, 0xFFFFFFFEu,
                                   CallerSecurity::NonSecureSide),
             ConfigStatus::ReservedBits);
    CHECK(!engine.domLockLocked());
    CHECK_EQ(engine.writeRegister(REG_DOM_LOCK, 0x3u, CallerSecurity::SecureSide),
             ConfigStatus::ReservedBits);
    CHECK(!engine.domLockLocked());

    CHECK_EQ(engine.lockDom(CallerSecurity::SecureSide), ConfigStatus::Ok);
    CHECK(engine.domLockLocked());
    CHECK_EQ(engine.readRegister(REG_DOM_LOCK), LOCK_BIT);

    // 类型化 API 的任何归属/安全态改写被永久阻断，原值不变
    CHECK_EQ(engine.setMasterDomain(MAS_ID_AP_NS, DOM_ID_TEE), ConfigStatus::Locked);
    CHECK_EQ(engine.setMasterSecure(MAS_ID_AP_NS, true), ConfigStatus::Locked);
    CHECK_EQ(engine.setMasterDomain(MAS_ID_TEE, DOM_ID_MODEM), ConfigStatus::Locked);
    MasterBinding ap = engine.masterBinding(MAS_ID_AP_NS);
    CHECK_EQ(ap.dom, DOM_ID_AP);
    CHECK(!ap.secure);
    MasterBinding tee = engine.masterBinding(MAS_ID_TEE);
    CHECK_EQ(tee.dom, DOM_ID_TEE);
    CHECK(tee.secure);

    // MMIO 路径：非安全侧伪造 MAS_DOM / MAS_SEC_ATTR 全部拒绝且镜像不变
    CHECK_EQ(engine.writeRegister(REG_MAS_DOM_0, 0x00000001u,
                                   CallerSecurity::NonSecureSide),
             ConfigStatus::Locked);
    CHECK_EQ(engine.readRegister(REG_MAS_DOM_0), 0x00000100u);
    CHECK_EQ(engine.writeRegister(REG_MAS_SEC_ATTR, 0x0000FFFFu,
                                   CallerSecurity::NonSecureSide),
             ConfigStatus::Locked);
    CHECK_EQ(engine.readRegister(REG_MAS_SEC_ATTR), 0x00000004u);

    // 锁位本身不可清除 / 不可改写
    CHECK_EQ(engine.writeRegister(REG_DOM_LOCK, 0x0u,
                                   CallerSecurity::NonSecureSide),
             ConfigStatus::Locked);
    CHECK_EQ(engine.writeRegister(REG_DOM_LOCK, LOCK_BIT,
                                   CallerSecurity::SecureSide),
             ConfigStatus::Locked);
    CHECK(engine.domLockLocked());

    // 锁之间相互独立：DOM_LOCK 不影响 APC 表编程
    CHECK_EQ(engine.setPermission(DOM_ID_AP, 0, SEC_RW_ONLY), ConfigStatus::Ok);
    CHECK_EQ(engine.writeApcRegister(0, 0, 0x12345678u), ConfigStatus::Ok);

    // 系统复位是唯一解除路径，且配置恢复默认、可重新写入
    engine.systemReset();
    CHECK(!engine.domLockLocked());
    CHECK(!engine.apcLockLocked());
    CHECK_EQ(engine.readRegister(REG_DOM_LOCK), 0u);
    CHECK_EQ(engine.readRegister(REG_MAS_DOM_0), 0u);
    CHECK_EQ(engine.readRegister(REG_MAS_SEC_ATTR), 0u);
    CHECK(engine.auditLog().empty());
    CHECK(engine.firstViolation() == nullptr);
    CHECK_EQ(engine.setMasterDomain(0, DOM_ID_DMA), ConfigStatus::Ok);
    CHECK_EQ(engine.setPermission(0, 0, FORBIDDEN), ConfigStatus::Ok);
}

// ---------------------------------------------------------------------------
// 7. APC_LOCK 不可逆锁止权限表与窗口配置
// ---------------------------------------------------------------------------

DEVAPC_TEST(test_apc_lock_irreversible) {
    DevApcEngine engine;
    SlaveWindowConfig cfg;
    cfg.name = "periph";
    cfg.base = 0x1000ULL;
    cfg.size = 0x1000;
    cfg.perm.fill(NO_PROTECTION);
    cfg.perm[DOM_ID_AP] = SEC_RW_NS_R;
    CHECK_EQ(engine.addSlaveWindow(cfg), ConfigStatus::Ok);
    CHECK_EQ(engine.setPermission(DOM_ID_AP, 0, SEC_RW_ONLY), ConfigStatus::Ok);
    const uint32_t word_before = engine.apcRegisterWord(DOM_ID_AP, 0);

    CHECK_EQ(engine.writeRegister(REG_APC_LOCK, LOCK_BIT,
                                  CallerSecurity::SecureSide),
             ConfigStatus::Ok);
    CHECK(engine.apcLockLocked());
    CHECK_EQ(engine.readRegister(REG_APC_LOCK), LOCK_BIT);

    // 权限表所有改写路径阻断（安全侧与非安全侧）
    CHECK_EQ(engine.setPermission(DOM_ID_AP, 0, FORBIDDEN), ConfigStatus::Locked);
    CHECK_EQ(engine.writeApcRegister(DOM_ID_AP, 0, 0xFFFFFFFFu,
                                     CallerSecurity::NonSecureSide),
             ConfigStatus::Locked);
    CHECK_EQ(engine.writeRegister(REG_APC_BASE, 0xFFFFFFFFu,
                                  CallerSecurity::SecureSide),
             ConfigStatus::Locked);
    CHECK_EQ(engine.addSlaveWindow("new", 0x2000ULL, 0x1000), ConfigStatus::Locked);
    CHECK_EQ(engine.setWindowRange(0, 0x1000ULL, 0x2000), ConfigStatus::Locked);

    // 锁前镜像逐位保持
    CHECK_EQ(engine.apcRegisterWord(DOM_ID_AP, 0), word_before);
    CHECK_EQ(engine.permission(DOM_ID_AP, 0), SEC_RW_ONLY);
    CHECK_EQ(engine.windows().size(), 1u);
    CHECK_EQ(engine.windows()[0].size, 0x1000u);

    // APC_LOCK 不影响主控域表
    CHECK_EQ(engine.setMasterDomain(MAS_ID_AP_NS, DOM_ID_TEE), ConfigStatus::Ok);

    // 锁不可清除
    CHECK_EQ(engine.writeRegister(REG_APC_LOCK, 0x0u,
                                  CallerSecurity::NonSecureSide),
             ConfigStatus::Locked);
    CHECK(engine.apcLockLocked());

    engine.systemReset();
    CHECK(!engine.apcLockLocked());
    CHECK_EQ(engine.writeApcRegister(0, 0, 0x00000000u), ConfigStatus::Ok);
    CHECK_EQ(engine.addSlaveWindow("after-reset", 0x9000ULL, 0x1000),
             ConfigStatus::Ok);
}

// ---------------------------------------------------------------------------
// 8. 矩阵仲裁：题目点名的三类拦截 + 正常放行
// ---------------------------------------------------------------------------

DEVAPC_TEST(test_matrix_arbitration_intercepts) {
    DevApcEngine engine = build_matrix_engine();

    // 非安全主控读 SEC_RW_ONLY -> 拒绝，记录精确
    ArbitrationResult ns_read_sec_only =
        engine.arbitrateMaster(MAS_ID_AP_NS, 0x00010000ULL, 4, /*write=*/false);
    CHECK(!ns_read_sec_only.allowed);
    CHECK_EQ(ns_read_sec_only.reason, ViolationReason::PermissionDenied);
    CHECK_EQ(ns_read_sec_only.violation.address, 0x00010000ULL);
    CHECK_EQ(ns_read_sec_only.violation.master_id, MAS_ID_AP_NS);
    CHECK_EQ(ns_read_sec_only.violation.bound_dom, DOM_ID_AP);
    CHECK(!ns_read_sec_only.violation.bound_secure);
    CHECK_EQ(ns_read_sec_only.violation.permission, SEC_RW_ONLY);
    CHECK_EQ(ns_read_sec_only.violation.window_name, "W_SEC");
    CHECK(!ns_read_sec_only.violation.is_write);

    // 非安全主控写 SEC_RW_ONLY -> 拒绝
    CHECK(!engine.arbitrateMaster(MAS_ID_AP_NS, 0x00010004ULL, 4, true).allowed);

    // 安全 TEE 对 SEC_RW_ONLY 读/写 -> 放行
    CHECK(engine.arbitrateMaster(MAS_ID_TEE, 0x00010000ULL, 8, false).allowed);
    CHECK(engine.arbitrateMaster(MAS_ID_TEE, 0x00010000ULL, 8, true).allowed);

    // SEC_RW_NS_R：NS 读放行、NS 写拦截（核心规则）
    CHECK(engine.arbitrateMaster(MAS_ID_AP_NS, 0x00020000ULL, 16, false).allowed);
    ArbitrationResult ns_write_ns_r =
        engine.arbitrateMaster(MAS_ID_AP_NS, 0x00020100ULL, 4, true);
    CHECK(!ns_write_ns_r.allowed);
    CHECK_EQ(ns_write_ns_r.reason, ViolationReason::PermissionDenied);
    CHECK_EQ(ns_write_ns_r.violation.address, 0x00020100ULL);
    CHECK_EQ(ns_write_ns_r.violation.permission, SEC_RW_NS_R);
    CHECK(ns_write_ns_r.violation.is_write);

    // 安全 TEE 对 SEC_RW_NS_R 读/写放行
    CHECK(engine.arbitrateMaster(MAS_ID_TEE, 0x00020000ULL, 16, false).allowed);
    CHECK(engine.arbitrateMaster(MAS_ID_TEE, 0x00020000ULL, 16, true).allowed);

    // FORBIDDEN：NS 与安全主控、读与写全部拒绝
    CHECK(!engine.arbitrateMaster(MAS_ID_AP_NS, 0x00030000ULL, 4, false).allowed);
    CHECK(!engine.arbitrateMaster(MAS_ID_AP_NS, 0x00030000ULL, 4, true).allowed);
    CHECK(!engine.arbitrateMaster(MAS_ID_TEE, 0x00030000ULL, 4, false).allowed);
    CHECK(!engine.arbitrateMaster(MAS_ID_TEE, 0x00030000ULL, 4, true).allowed);

    // NO_PROTECTION：NS 读/写与基带访问全部放行
    CHECK(engine.arbitrateMaster(MAS_ID_AP_NS, 0x00040000ULL, 32, false).allowed);
    CHECK(engine.arbitrateMaster(MAS_ID_AP_NS, 0x00040000ULL, 32, true).allowed);
    CHECK(engine.arbitrateMaster(MAS_ID_MODEM, 0x00040000ULL, 32, true).allowed);

    // 未映射地址 -> UnmappedAddress
    ArbitrationResult unmapped = engine.arbitrateMaster(MAS_ID_AP_NS, 0x50000000ULL, 8, false);
    CHECK(!unmapped.allowed);
    CHECK_EQ(unmapped.reason, ViolationReason::UnmappedAddress);
    CHECK_EQ(unmapped.violation.address, 0x50000000ULL);
}

// ---------------------------------------------------------------------------
// 9. 跨从属窗口边界突发：整笔阻断 + 首次违例地址精确到边界
// ---------------------------------------------------------------------------

DEVAPC_TEST(test_cross_slave_burst_blocked) {
    DevApcEngine engine; // 默认全 NO_PROTECTION，几何是唯一裁决因素
    CHECK_EQ(engine.addSlaveWindow("A", 0x00001000ULL, 0x1000), ConfigStatus::Ok); // [1000,2000)
    CHECK_EQ(engine.addSlaveWindow("B", 0x00002000ULL, 0x1000), ConfigStatus::Ok); // [2000,3000)
    CHECK_EQ(engine.addSlaveWindow("C", 0x00010000ULL, 0x1000), ConfigStatus::Ok);
    CHECK_EQ(engine.addSlaveWindow("TOP", 0xFFFFFFFFFFFFFF00ULL, 0x00FF),
             ConfigStatus::Ok); // [..FF00, UINT64_MAX)，覆盖顶端地址

    // 窗口内突发放行，且不产生审计记录
    size_t audit_before = engine.auditLog().size();
    CHECK(engine.arbitrateMaster(0, 0x00001010ULL, 0x10, false).allowed);
    CHECK(engine.arbitrateMaster(0, 0x00001F00ULL, 0x100, true).allowed); // 恰好止于 0x2000
    CHECK_EQ(engine.auditLog().size(), audit_before);

    // 跨越 A->B 边界：整笔阻断，首次违例地址 = 边界 0x2000
    ArbitrationResult crossing =
        engine.arbitrateMaster(0, 0x00001F80ULL, 0x100, true); // [1F80,2080)
    CHECK(!crossing.allowed);
    CHECK_EQ(crossing.reason, ViolationReason::CrossWindowBoundary);
    CHECK_EQ(crossing.violation.address, 0x00002000ULL);
    CHECK_EQ(crossing.violation.master_id, 0u);
    CHECK_EQ(crossing.violation.window_slave_index, 0u);
    CHECK_EQ(crossing.violation.window_name, "A");
    CHECK_EQ(engine.auditLog().size(), audit_before + 1); // 整笔仅一条记录

    // 大突发跨越多窗，首个坏字节仍是 A 的上界
    ArbitrationResult wide =
        engine.arbitrateMaster(0, 0x00001000ULL, 0x2000, false); // [1000,3000)
    CHECK_EQ(wide.reason, ViolationReason::CrossWindowBoundary);
    CHECK_EQ(wide.violation.address, 0x00002000ULL);

    // 从 B 内部跨越 B 上界
    ArbitrationResult b_cross =
        engine.arbitrateMaster(0, 0x00002F80ULL, 0x100, false);
    CHECK_EQ(b_cross.reason, ViolationReason::CrossWindowBoundary);
    CHECK_EQ(b_cross.violation.address, 0x00003000ULL);
    CHECK_EQ(b_cross.violation.window_name, "B");

    // 起点位于空洞
    ArbitrationResult gap = engine.arbitrateMaster(0, 0x00005000ULL, 16, false);
    CHECK_EQ(gap.reason, ViolationReason::UnmappedAddress);
    CHECK_EQ(gap.violation.address, 0x00005000ULL);

    // 64 位回绕突发
    ArbitrationResult wrap =
        engine.arbitrateMaster(0, 0xFFFFFFFFFFFFFFF0ULL, 0x20, true);
    CHECK_EQ(wrap.reason, ViolationReason::AddressWrap);
    CHECK_EQ(wrap.violation.address, 0xFFFFFFFFFFFFFFF0ULL);

    // 长度 0 非法事务
    ArbitrationResult zero = engine.arbitrateMaster(0, 0x1000ULL, 0, false);
    CHECK_EQ(zero.reason, ViolationReason::InvalidTransaction);
}

// ---------------------------------------------------------------------------
// 10. 伪造 DOM_ID / 安全态越权识别
// ---------------------------------------------------------------------------

DEVAPC_TEST(test_forged_domain_detected) {
    DevApcEngine engine;
    CHECK_EQ(engine.setMasterDomain(MAS_ID_AP_NS, DOM_ID_AP), ConfigStatus::Ok);
    CHECK_EQ(engine.setMasterSecure(MAS_ID_AP_NS, false), ConfigStatus::Ok);
    CHECK_EQ(engine.setMasterDomain(MAS_ID_TEE, DOM_ID_TEE), ConfigStatus::Ok);
    CHECK_EQ(engine.setMasterSecure(MAS_ID_TEE, true), ConfigStatus::Ok);
    // 该外设对所有域为 SEC_RW_ONLY：只有真实安全 TEE 可访问
    CHECK_EQ(engine.addSlaveWindow("TEE_PERIPH", 0x00060000ULL, 0x1000,
                                   SEC_RW_ONLY),
             ConfigStatus::Ok);

    // AP 普通主控在事务上谎称自己是 DOM1 安全 TEE：必须在身份交叉校验处拦截，
    // 即使“声称身份”本可通过矩阵也不放行。
    ArbitrationResult forged = engine.arbitrate(
        BusTransaction::spoofed(MAS_ID_AP_NS, DOM_ID_TEE, /*secure=*/true,
                                0x00060000ULL, 4, true));
    CHECK(!forged.allowed);
    CHECK_EQ(forged.reason, ViolationReason::ForgedDomId);
    CHECK_EQ(forged.violation.address, 0x00060000ULL);
    CHECK_EQ(forged.violation.master_id, MAS_ID_AP_NS);
    CHECK_EQ(forged.violation.bound_dom, DOM_ID_AP);
    CHECK(!forged.violation.bound_secure);
    CHECK_EQ(forged.violation.presented_dom, DOM_ID_TEE);
    CHECK(forged.violation.presented_secure);
    CHECK(forged.violation.has_presentation);

    // 声明与真实绑定一致时，正常进入矩阵并按真实绑定裁决（NS 读 SEC_RW_ONLY 拒）
    ArbitrationResult consistent = engine.arbitrate(
        BusTransaction::spoofed(MAS_ID_AP_NS, DOM_ID_AP, false,
                                0x00060000ULL, 4, false));
    CHECK_EQ(consistent.reason, ViolationReason::PermissionDenied);
    CHECK_EQ(consistent.violation.bound_dom, DOM_ID_AP);

    // TEE 主控把安全态伪造成非安全
    ArbitrationResult secure_spoof = engine.arbitrate(
        BusTransaction::spoofed(MAS_ID_TEE, DOM_ID_TEE, false,
                                0x00060000ULL, 4, true));
    CHECK_EQ(secure_spoof.reason, ViolationReason::ForgedDomId);

    // 未知主控标识
    ArbitrationResult unknown = engine.arbitrateMaster(99, 0x00060000ULL, 4, false);
    CHECK_EQ(unknown.reason, ViolationReason::UnknownMaster);

    // 诚实 TEE 路径放行，证明无声明时不误报伪造
    CHECK(engine.arbitrateMaster(MAS_ID_TEE, 0x00060000ULL, 4, true).allowed);
}

// ---------------------------------------------------------------------------
// 11. VIO_STA / VIO_DBG 与审计日志：首次违例精确捕获 + W1C + 序列
// ---------------------------------------------------------------------------

DEVAPC_TEST(test_violation_audit_and_registers) {
    DevApcEngine engine;
    CHECK_EQ(engine.setMasterDomain(0, DOM_ID_AP), ConfigStatus::Ok);
    CHECK_EQ(engine.setMasterSecure(0, false), ConfigStatus::Ok);
    CHECK_EQ(engine.addSlaveWindow("W1", 0x00070000ULL, 0x1000, SEC_RW_ONLY),
             ConfigStatus::Ok); // slot0
    CHECK_EQ(engine.addSlaveWindow("W2", 0x00080000ULL, 0x1000, NO_PROTECTION),
             ConfigStatus::Ok); // slot1

    // 第一条违例：NS 读 SEC_RW_ONLY @ 0x70000
    ArbitrationResult v1 = engine.arbitrateMaster(0, 0x00070000ULL, 4, false);
    CHECK_EQ(v1.reason, ViolationReason::PermissionDenied);

    // 第二条：跨窗口边界，首次坏字节 0x81000
    ArbitrationResult v2 = engine.arbitrateMaster(0, 0x00080F80ULL, 0x100, true);
    CHECK_EQ(v2.reason, ViolationReason::CrossWindowBoundary);
    CHECK_EQ(v2.violation.address, 0x00081000ULL);

    // 第三条：伪造 DOM
    ArbitrationResult v3 = engine.arbitrate(
        BusTransaction::spoofed(0, DOM_ID_TEE, true, 0x00070000ULL, 4, true));
    CHECK_EQ(v3.reason, ViolationReason::ForgedDomId);

    CHECK_EQ(engine.violationCount(), 3u);
    CHECK_EQ(engine.auditLog().size(), 3u);
    CHECK_EQ(engine.auditLog()[0].sequence, 1u);
    CHECK_EQ(engine.auditLog()[1].sequence, 2u);
    CHECK_EQ(engine.auditLog()[2].sequence, 3u);
    CHECK_EQ(engine.auditLog()[0].reason, ViolationReason::PermissionDenied);
    CHECK_EQ(engine.auditLog()[1].reason, ViolationReason::CrossWindowBoundary);
    CHECK_EQ(engine.auditLog()[2].reason, ViolationReason::ForgedDomId);

    // VIO_DBG 锁定“首次”违例（即使后续还有两条）
    const ViolationRecord* first = engine.firstViolation();
    CHECK(first != nullptr);
    CHECK_EQ(first->sequence, 1u);
    CHECK_EQ(first->address, 0x00070000ULL);
    CHECK_EQ(first->master_id, 0u);
    CHECK_EQ(first->bound_dom, DOM_ID_AP);
    CHECK(!first->bound_secure);
    CHECK_EQ(engine.lastViolation()->sequence, 3u);

    // VIO_STA 粘性位 / 首因 / 计数
    const uint32_t sta = engine.readRegister(REG_VIO_STA);
    CHECK((sta & VIO_STA_PENDING) != 0u);
    CHECK((sta & VIO_STA_PERM_DENIED) != 0u);
    CHECK((sta & VIO_STA_BOUNDARY) != 0u);
    CHECK((sta & VIO_STA_FORGED) != 0u);
    CHECK_EQ((sta & VIO_STA_REASON_MASK) >> VIO_STA_REASON_SHIFT,
             static_cast<uint32_t>(ViolationReason::PermissionDenied));
    CHECK_EQ((sta & VIO_STA_COUNT_MASK) >> VIO_STA_COUNT_SHIFT, 3u);

    // VIO_DBG 地址/主控打包寄存器
    CHECK_EQ(engine.readRegister(REG_VIO_DBG_ADDR_LO), 0x00070000u);
    CHECK_EQ(engine.readRegister(REG_VIO_DBG_ADDR_HI), 0u);
    const uint32_t dbg_master = engine.readRegister(REG_VIO_DBG_MASTER);
    CHECK_EQ(dbg_master & 0xFFu, 0u);                 // master_id
    CHECK_EQ((dbg_master >> 8) & 0x0Fu, DOM_ID_AP);  // bound dom
    CHECK((dbg_master & (1u << 12)) == 0u);         // bound secure = 0
    const uint32_t dbg_info = engine.readRegister(REG_VIO_DBG_INFO);
    CHECK_EQ(dbg_info & 0x0Fu,
             static_cast<uint32_t>(ViolationReason::PermissionDenied));
    CHECK_EQ((dbg_info >> 22) & 0x3u, static_cast<uint32_t>(SEC_RW_ONLY));

    // 调试寄存器只读
    CHECK_EQ(engine.writeRegister(REG_VIO_DBG_ADDR_LO, 0xDEADBEEFu),
             ConfigStatus::ReadOnlyRegister);

    // W1C 清除：状态与首次捕获清零，但审计日志保留
    CHECK_EQ(engine.writeRegister(REG_VIO_STA, VIO_STA_PENDING), ConfigStatus::Ok);
    CHECK_EQ(engine.readRegister(REG_VIO_STA), 0u);
    CHECK(engine.firstViolation() == nullptr);
    CHECK_EQ(engine.readRegister(REG_VIO_DBG_ADDR_LO), 0u);
    CHECK_EQ(engine.auditLog().size(), 3u);

    // 清除后的新违例成为新的首次捕获，审计序列连续
    ArbitrationResult v4 = engine.arbitrateMaster(0, 0x00070000ULL, 4, true);
    CHECK_EQ(v4.reason, ViolationReason::PermissionDenied); // NS 写 SEC_RW_ONLY
    CHECK_EQ(engine.auditLog().size(), 4u);
    CHECK_EQ(engine.firstViolation()->sequence, 4u);
    CHECK_EQ(engine.firstViolation()->address, 0x00070000ULL);
    CHECK_EQ((engine.readRegister(REG_VIO_STA) & VIO_STA_COUNT_MASK) >>
                 VIO_STA_COUNT_SHIFT,
             1u); // 新粘性窗口计数

    // clearVioStatus() 语义入口等价
    engine.clearVioStatus();
    CHECK_EQ(engine.vioSta(), 0u);
    CHECK(engine.firstViolation() == nullptr);
    CHECK_EQ(engine.auditLog().size(), 4u);
}

// ---------------------------------------------------------------------------
// 12. 寄存器访问边界与配置失败不产生总线违例
// ---------------------------------------------------------------------------

DEVAPC_TEST(test_register_access_and_config_errors) {
    DevApcEngine engine;
    CHECK_EQ(engine.writeRegister(0x00000999u, 0u), ConfigStatus::UnknownRegister);
    CHECK_EQ(engine.writeRegister(REG_VIO_STA, 0x00010000u), ConfigStatus::ReservedBits);
    CHECK_EQ(engine.writeRegister(REG_VIO_STA, 0x00000080u), ConfigStatus::ReservedBits);
    CHECK_EQ(engine.writeRegister(REG_DOM_LOCK, 0x00000002u), ConfigStatus::ReservedBits);
    CHECK_EQ(engine.writeRegister(REG_APC_LOCK, 0x80000000u), ConfigStatus::ReservedBits);
    CHECK_EQ(engine.readRegister(0x00000999u), 0u);
    CHECK_EQ(engine.readRegister(0x00000380u), 0u); // 未实现寄存器区

    // 配置类拒绝属于固件配置错误，不得写入 VIO 审计
    CHECK_EQ(engine.addSlaveWindow("bad", 0x1000ULL, 0), ConfigStatus::WindowZeroSize);
    CHECK_EQ(engine.setMasterDomain(5, 16), ConfigStatus::InvalidDomain);
    CHECK_EQ(engine.setMasterDomain(16, 0), ConfigStatus::InvalidMaster);
    CHECK_EQ(engine.setPermission(16, 0, NO_PROTECTION), ConfigStatus::InvalidDomain);
    CHECK_EQ(engine.violationCount(), 0u);
    CHECK_EQ(engine.vioSta(), 0u);
}

// ---------------------------------------------------------------------------
// main：运行全部注册用例
// ---------------------------------------------------------------------------

int main() {
    std::printf("DevAPC C++17 model — unit tests\n");
    int ran = 0;
    for (const testfw::TestEntry& test : testfw::registry()) {
        std::printf("[RUN ] %s\n", test.name);
        test.fn();
        ++ran;
    }
    std::printf("\n----------------------------------------\n");
    std::printf("tests=%d checks=%d failures=%d\n", ran, testfw::check_count(),
                testfw::failure_count());
    return testfw::failure_count() == 0 ? 0 : 1;
}
