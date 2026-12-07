# DevAPC 多域外设访问控制矩阵建模库（C++17）

面向移动 SoC 安全启动与总线权限验证宿主的**无第三方依赖、命名空间隔离的 C++17 库**，
对 MediaTek DevAPC（Device Access Permission Controller）的多域外设访问控制矩阵
进行可执行建模。核心代码仅使用 C++17 标准库，核心配置接口以状态码返回错误、不抛异常，
可直接编入固件宿主、验证平台或单元测试。

## 建模范围

- **16 个总线安全域** `DOM_ID 0..15`：`DOM_ID_AP(0)`、`DOM_ID_TEE(1)`、
  `DOM_ID_MODEM(2)`、`DOM_ID_CP(3)`、`DOM_ID_DMA(4)`，其余预留扩展。
- **主控域分配表** `MAS_DOM`（每主控 4-bit DOM_ID，8 个/寄存器）与
  `MAS_SEC_ATTR`（每主控 1-bit 安全态，共 16 个主控）。
- **从属外设二维权限表** `[DOM_ID][slave]`：每权限为 2-bit 编码
  `NO_PROTECTION(0b00)` / `SEC_RW_ONLY(0b01)` / `SEC_RW_NS_R(0b10)` /
  `FORBIDDEN(0b11)`，16 个字段紧密打包进一个 32 位 APC 寄存器
  （`field i` 位于 `bits[2i+1:2i]`）；每域 4 个 APC 寄存器组覆盖 64 个从属槽位。
- **一次性不可逆锁** `DOM_LOCK`（保护主控归属/安全态）与 `APC_LOCK`
  （保护从属窗口与权限表）：置位后安全侧与非安全侧的任何改写都被永久阻断，
  仅 `systemReset()`（系统复位）可解除并回到上电默认。
- **违例记录寄存器** `VIO_STA`（粘性状态 + 首因 + 计数，W1C）与
  `VIO_DBG_INFO / VIO_DBG_ADDR_LO/HI / VIO_DBG_MASTER`（首次违例捕获），
  另提供主机侧完整审计日志 `auditLog()`。
- **配置写入校验**：寄存器保留位拒绝、外设地址窗口两两不重叠（端点相接合法）、
  `base+size` 与突发 `addr+len` 的 64 位回绕检测。
- **总线仲裁**：以 `master_id` 在 MAS 表中的**真实绑定** DOM_ID/安全态与读写方向
  查表裁决；识别事务声称身份与绑定不符的**伪造 DOM_ID**；对跨越所属从属窗口边界的
  突发**整笔阻断**，并把**首个坏字节地址**与主控标识精确写入违例记录。

## 目录结构

```
include/devapc/devapc.hpp   公共 API 与寄存器/编码定义（唯一需要包含的头）
src/devapc.cpp              引擎实现（可编译为静态库 devapc）
tests/test_devapc.cpp       零依赖单元测试（自带断言框架，12 个用例 / 403 项断言）
examples/demo.cpp           上电配置→锁止→攻击裁决→审计打印的接入示例
CMakeLists.txt              构建 devapc 静态库、devapc_tests（CTest）、devapc_demo
Makefile                    免 CMake 的直接编译入口（make test / make demo）
```

## 构建与测试

```bash
# 方式一：CMake + CTest
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure

# 方式二：Make（直接调用编译器，无需 ar）
make test        # 构建 build-make/devapc_tests 并运行
make demo        # 构建并运行示例

# 方式三：单条命令直接接入编译
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Iinclude \
  tests/test_devapc.cpp src/devapc.cpp -o devapc_tests
./devapc_tests
```

当前环境下 `ctest` 结果：`100% tests passed`；测试输出
`tests=12 checks=403 failures=0`；并用 `-fsanitize=address,undefined`
与 `-Wconversion -Wsign-conversion -Wshadow` 严格选项验证无告警、无运行时异常。

## 快速接入

```cpp
#include "devapc/devapc.hpp"
using namespace devapc;

DevApcEngine apc;

// 主控真实绑定（MAS_DOM / MAS_SEC_ATTR）
apc.setMasterDomain(MAS_ID_AP_NS, DOM_ID_AP);
apc.setMasterSecure(MAS_ID_AP_NS, /*secure=*/false);
apc.setMasterDomain(MAS_ID_TEE, DOM_ID_TEE);
apc.setMasterSecure(MAS_ID_TEE, /*secure=*/true);

// 从属窗口 + 二维权限矩阵
SlaveWindowConfig sec_engine;
sec_engine.name = "SEC_ENGINE";
sec_engine.base = 0x2000'0000ULL;
sec_engine.size = 0x1000;
sec_engine.perm.fill(FORBIDDEN);
sec_engine.perm[DOM_ID_TEE] = SEC_RW_ONLY;   // 仅 TEE 安全域可读写
apc.addSlaveWindow(sec_engine);

// 安全启动完成后不可逆锁止
apc.lockDom(CallerSecurity::SecureSide);
apc.lockApc(CallerSecurity::SecureSide);

// 总线仲裁：引擎按 master_id 的真实绑定裁决
ArbitrationResult r =
    apc.arbitrateMaster(MAS_ID_AP_NS, 0x2000'0000ULL, /*length=*/4, /*write=*/false);
if (!r.allowed) {
    // r.reason == ViolationReason::PermissionDenied
    // r.violation.address / master_id / bound_dom ... 即精确审计信息
}
```

需要建模“主控在总线上伪造 DOM_ID”时，使用带声明的事务：

```cpp
auto tx = BusTransaction::spoofed(
    MAS_ID_AP_NS, /*presented_dom=*/DOM_ID_TEE, /*presented_secure=*/true,
    0x2000'0000ULL, 4, /*write=*/true);
auto r = apc.arbitrate(tx); // reason == ForgedDomId
```

接入已有工程时，将 `include/` 加入包含路径并把 `src/devapc.cpp` 编入目标即可；
或在 CMake 中 `add_subdirectory(<本库路径>)` 后
`target_link_libraries(<your_target> PRIVATE devapc)`。

## 权限裁决真值表

| 编码 | 值 | 安全主控读 | 安全主控写 | 非安全读 | 非安全写 |
| --- | --- | --- | --- | --- | --- |
| `NO_PROTECTION` | 0b00 | 允许 | 允许 | 允许 | 允许 |
| `SEC_RW_ONLY` | 0b01 | 允许 | 允许 | **拒绝** | **拒绝** |
| `SEC_RW_NS_R` | 0b10 | 允许 | 允许 | 允许 | **拒绝** |
| `FORBIDDEN` | 0b11 | 拒绝 | 拒绝 | 拒绝 | 拒绝 |

裁决顺序：事务长度/主控合法性 → 绑定解析与伪造校验 → 区间回绕 → 窗口归属 →
突发是否完整落在单一窗口内 → 二维权限查表。结构类违例（回绕/越窗）优先于权限拒绝，
因此跨窗突发记录的首次坏地址是窗口排他上界（边界首字节）。

## 寄存器映射（`writeRegister/readRegister`）

| 偏移 | 寄存器 | 关键位 / 语义 |
| --- | --- | --- |
| `0x000` | `REG_DOM_LOCK` | bit0 `DOM_LOCK`；其余位为保留位（写非零保留位返回 `ReservedBits`） |
| `0x004` | `REG_APC_LOCK` | bit0 `APC_LOCK` |
| `0x008` | `REG_VIO_STA` | bit0 pending；bit1..5 分类粘性位；bits[11:8] 首因；bits[31:16] 计数；低 6 位 W1C |
| `0x00C` | `REG_VIO_DBG_INFO` | 原因/声明域/声明安全态/窗口槽位/权限编码/方向（只读） |
| `0x010/0x014` | `REG_VIO_DBG_ADDR_LO/HI` | 首次违例 64 位地址（只读） |
| `0x018` | `REG_VIO_DBG_MASTER` | bits[7:0] master_id；bits[11:8] 真实 DOM_ID；bit12 真实安全态（只读） |
| `0x020` | `REG_MAS_SEC_ATTR` | bit i = master i 安全属性；bits[31:16] 保留 |
| `0x030` | `REG_MAS_DOM_0` | master 0..7，每 4-bit 一个 DOM_ID（nibble i） |
| `0x034` | `REG_MAS_DOM_1` | master 8..15 |
| `0x100..0x1FC` | APC 寄存器组 | `offset = 0x100 + 4*(dom*4 + group)`，`group=0..3`；每字 16 个 2-bit 权限字段 |

## 锁、复位与审计语义

- 锁寄存器写 `1` 即永久置位；锁后对锁寄存器自身的写、以及经类型化 API 或
  MMIO 路径对 `MAS_DOM/MAS_SEC_ATTR`（`DOM_LOCK`）和 APC 表/窗口配置
  （`APC_LOCK`）的改写均返回 `ConfigStatus::Locked`，原值保持不变；
  `CallerSecurity::SecureSide` 与 `NonSecureSide` 两条路径行为一致。
- `systemReset()` 等价系统复位：清锁、清 `VIO_STA/VIO_DBG` 与审计日志，
  主控绑定恢复 `dom=0/secure=false`，权限表恢复全 `NO_PROTECTION`，窗口清空。
- `clearVioStatus()` / 向 `VIO_STA` 写任意低 6 位 W1C：清粘性状态与
  `VIO_DBG` 首次捕获；`auditLog()` 作为主机侧审计轨迹保留全部记录，
  序号自复位起单调递增。
- 未落入任何已配置窗口的地址按默认拒绝处理（`ViolationReason::UnmappedAddress`）。
- 该引擎为单线程宿主模型，不做内部同步；如需多线程访问请由接入方加锁。

## 测试覆盖

`tests/test_devapc.cpp` 为自带的注册式断言框架（无 GoogleTest 等依赖），覆盖：

- 2-bit 位域紧密打包的精确位模式、全编码循环与解包往返；
- 四档权限 × 安全态 × 读写方向共 16 种组合真值表；
- APC/MAS 寄存器映射、保留位校验、越界参数与非对齐访问；
- 窗口重叠/相接/包含、64 位回绕、零长、64 槽容量与显式槽位冲突；
- `DOM_LOCK` / `APC_LOCK` 不可逆：类型化与 MMIO 双路径、安全/非安全双侧、
  锁位不可清除、锁间独立性、复位后恢复可写；
- 矩阵拦截 `SEC_RW_ONLY` 非安全 R/W、`SEC_RW_NS_R` 非安全写、`FORBIDDEN` 全拒；
- 跨从属窗口边界突发整笔阻断、边界首字节地址 `0x2000/0x3000/0x81000` 精确记录、
  恰好止于边界放行、回绕与零长事务；
- 伪造 DOM_ID / 安全态识别，声明与绑定一致时回落真实裁决，未知主控拒绝；
- `VIO_STA` 粘性位/首因/计数、`VIO_DBG` 首次捕获与地址/主控打包、W1C 清除、
  审计序列连续性。
