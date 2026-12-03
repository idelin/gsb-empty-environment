# TCG Opal 2.0 安全管理协议库（`tcg_opal`）

一个零第三方依赖、可嵌入固件控制面的 C++17 协议库，实现 TCG Opal 2.0
自加密存储（SED）管理会话所依赖的分层令牌流与核心访问控制策略：

- 忠实编码/解析 **ComPacket → Packet → SubPacket → Token** 分层报文与
  TCG Core 2.01 数据令牌（Tiny / Short / Medium / Long Atom + Empty），
  对截断、长度越界、保留标签、填充藏匿、长度未对齐等**伪造令牌流**严格拒绝。
- 以 `RangeTable` 维护**全局锁（Locking Range 0）与各子区间 LBA 范围的互斥边界**：
  子区间必须包含于设备容量内、彼此两两不重叠；重叠配置在落表前即被拒绝，
  数据面按“最具体区间优先”解析，杜绝借重叠区间越权。
- 以 `SessionManager` 维护会话号与单调序列号，拒绝未知会话、序列号回绕/重放与缺口。
- 以 `MbrShadowArea` + SHA-256 封印清单保证**启动前认证阶段 MBR Shadowing 视图完整性**：
  离线篡改在 `bootVerify()` 时被检出，预启动读取路径 fail-closed；影区写仅允许
  已认证 Admin。
- `ControlPlane` 外观同时提供**原生 C++ 策略 API** 与**原始 ComPacket 线协议入口**
  `processComPacket()`，两条路径共用同一套会话、凭证、区间与影区策略，并记录审计事件。

库本身只使用 C++17 标准库（控制面 facade 使用 `std::mutex`，协议核心无 threading 依赖），
可直接编入存储固件、仿真器或主机侧工具。

## 目录结构

```
CMakeLists.txt                 # 构建 tcg_opal 静态库 + opal_tests + opal_control_demo
include/tcg_opal/
  types.hpp                    # ByteView/ByteWriter、OpalError、Status/Result
  sha256.hpp                   # 自包含 FIPS 180-4 SHA-256 与常量时间比较
  token.hpp                    # TCG 令牌编解码（严格解析 + 自动宽度编码）
  packet.hpp                   # ComPacket/Packet/SubPacket 结构与成帧/解析
  uid.hpp                      # Opal 标准 UID 字节表（AdminSP/Locking/GlobalRange/MBR…）
  ranges.hpp                   # LbaRange/LockingRange/RangeTable 重叠互斥与访问决策
  session.hpp                  # Session/SessionManager/Authority 状态机
  mbr_shadow.hpp               # MBR 影区镜像 + SHA-256 封印清单
  command.hpp                  # 控制面命令剖面与命令帧构造
  control_plane.hpp             # 固件控制面统一入口
  tcg_opal.hpp                 # 聚合头文件
src/                           # 上述模块实现
tests/                         # 507 项断言 / 24 个测试用例（自带轻量注册框架）
examples/opal_control_demo.cpp # 端到端攻防演示（同时注册为 CTest 冒烟测试）
```

## 构建与测试

要求 C++17 编译器（Clang/GCC/AppleClang）与 CMake ≥ 3.16。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

预期：`opal_tests` 24/24 用例通过（507 项检查），`opal_control_demo` 退出码 0
（28 项攻防断言全部成立）。也可直接运行：

```bash
./build/opal_tests
./build/opal_control_demo
```

安装为固件/其他工程的依赖：

```bash
cmake --install build --prefix /path/to/sysroot
# 消费方：
#   #include <tcg_opal/tcg_opal.hpp>
#   链接 libtcg_opal.a 与 pthread
```

在 macOS 最小沙箱中若 `/usr/bin/ar` 是失效的 xcode-select 垫片，
`CMakeLists.txt` 会在检测到 `/Library/Developer/CommandLineTools/usr/bin/ar`
时自动改用真实工具；Linux/正常 Xcode 环境下该保护块为空操作。

## 快速上手（原生控制面 API）

```cpp
#include "tcg_opal/tcg_opal.hpp"
using namespace tcg::opal;

DeviceConfig cfg;                 // capacityLba、Admin PIN、失败锁定阈值等
ControlPlane plane(cfg);

auto session = plane.startSession(/*hostSessionNumber=*/0x1001);
plane.authenticate(session->value(), Authority::Admin, /*rangeId=*/0, "opal-admin");

LockingRange range;
range.id = 1;                     // 0 为全局区间，>=1 为子区间
range.name = "customer-a";
range.lba = LbaRange{/*start=*/10000, /*length=*/4096};
plane.configureRange(session->value(), range);   // 重叠/越界会返回 RangeOverlap 等错误

plane.unlockRange(session->value(), 1, AccessMode::ReadWrite);
AccessDecision decision = plane.checkDataAccess(10050, AccessMode::Read);
// decision.allowed == true，decision.rangeId == 1
```

## 线协议入口（固件安全收发路径）

固件从 Security Send/Receive 拿到完整 ComPacket 字节后，只需调用：

```cpp
std::vector<Byte> request = /* 主机发来的 ComPacket */;
Result<std::vector<Byte>> reply = plane.processComPacket(ByteView(request));
if (!reply.ok()) {
    // 结构性/会话层攻击：帧被拒绝（截断、伪造令牌、未知会话、序列号重放…）
    log_security_event(reply.status().describe());
    return; // 固件可丢弃/复位该管理事务
}
// reply.value() 是已封装好的响应 ComPacket，经 Security Receive 回送主机
```

线格式常量与 TCG Storage Architecture Core v2.01 / Opal Family Test Cases 一致：

| 层 | 头部长度 | 关键字段（大端） |
| --- | --- | --- |
| ComPacket | 20 | `Reserved u32@0`（置 0）、`ComID u16@4`、`ComIDExtension u16@6`、`OutstandingData u32@8`、`MinTransfer u32@12`、`Length u32@16` |
| Packet | 24 | `TperSessionNumber u32@0`、`HostSessionNumber u32@4`、`SequenceNumber u32@8`、`Reserved u16@12`、`AckType u16@14`、`Acknowledgement u32@16`、`Length u32@20` |
| SubPacket | 8 | `Kind u8@0`（数据类 0x00）、`Reserved 3B@1`、`Length u32@4`（令牌流长度） |
| Token | 变长 | Tiny `0xxxxxxx`（值在低 6 位，bit6 为有符号标志）；Short `10ttLLLL`（1B 头+≤15B）；Medium `110ttLLL LL`（2B 头+≤2047B）；Long `111000tt`+24 位长度（4B 头）；Empty `0xFF` |

长度字段均按 4 字节对齐，Packet 载荷末尾补零；严格模式下保留字段非零、
对齐错误或填充字节非零都会被判定为伪造/藏匿并拒绝。标准 Opal UID
（如 `AdminSP=00 00 02 05 00 00 00 01`、`LockingGlobalRange=00 00 08 02 …`、
`MBR=00 00 04 01 …`）以 8 字节 Short Bytes 令牌（`0xA8`）承载，见 `uid.hpp`。

库自带的命令剖面（`CommandId`）在 SubPacket 令牌流中承载控制面操作：
`StartSession / Authenticate / CloseSession / ConfigureRange / RemoveRange /
SetRangeLock / LockRange / UnlockRange / QueryRange / CheckAccess /
MbrProvision / MbrRead / MbrVerify / MbrPatch`。响应令牌流首 token 为状态码
（0 成功，否则为 `OpalError` 数值），其后为结果令牌。

## 安全模型与攻击阻断映射

| 威胁 | 库内防线 | 验证用例 |
| --- | --- | --- |
| 配置重叠区间劫持他人 LBA | `RangeTable::configure`  containment + 子区间两两不交校验，冲突即 `RangeOverlap`，不落表 | `range_table_enforces_disjoint_boundaries`、`control_plane_overlapping_range_attack_is_blocked` |
| 未认证会话解锁/改区间/改影区 | 会话 `authenticated/authority` 状态 + `authorizeRangeAccess`：全局区间仅 Admin，子区间需 Admin 或属主 User | `control_plane_authentication_and_user_scope`、`mbr_shadow_wire_tamper_is_fail_closed` |
| 伪造/畸形令牌流 | 严格令牌边界与标签校验、帧长/对齐/保留/填充校验 | `token_parser_rejects_forged_streams`、`framing_rejects_truncated_and_tampered`、`wire_forgery_replay_and_session_attacks` |
| 重放/乱序报文 | 每会话单调序列号，旧号 `SequenceReplay`、跳号 `InvalidSequence`、未知会话 `SessionNotFound`、控制会话只接受 StartSession | `wire_forgery_replay_and_session_attacks`、演示 [6] |
| 口令爆破 | 盐化 SHA-256 校验器 + 常量时间比较 + 连续失败锁定 | `control_plane_auth_lockout_after_failures`、`sha256_known_vectors_and_constant_time` |
| MBR Shadow 离线篡改 | 每次合法变更刷新 SHA-256 封印清单；启动 `bootVerify` 比对；篡改后 `MbrRead` fail-closed | `mbr_shadow_detects_offline_tampering`、`mbr_shadow_wire_tamper_is_fail_closed` |
| 越权行为无追溯 | 每次安全决策写入环形审计日志（动作/会话/权限/是否放行/错误码/明细） | `audit_log_records_denied_security_decisions` |

默认设备态：全局区间 `[0, capacityLba)` 与新建子区间均为**读写锁定**，
符合 SED 上电后、认证前的安全姿态；预启动阶段仅 MBR Shadow 视图可读且需完整性通过。

## 固件集成建议

- 将 `tcg_opal` 静态库链接进存储固件控制面；在 Security Protocol 0x01 的
  IF-SEND/IF-RECV 路径上把完整 ComPacket 交给 `ControlPlane::processComPacket`。
- `ShadowManifest`（SHA-256、版本、长度）应镜像到固件受保护 NVRAM/安全存储；
  `MbrShadowArea` 负责活动影区缓冲与校验逻辑。
- 凭证应替换为固件既有的 Opal SP/密钥派生体系；`CredentialStore` 仅提供
  可测试的盐化哈希参考实现，口令不会以明文保存。
- `ControlPlane` 内部以 `std::mutex` 串行化；若固件为单线程事件循环，
  可直接在任务上下文中调用。协议核心模块（token/packet/ranges/mbr/sha256）
  不持有全局状态，可独立复用。
- 每次拒绝建议同时上报固件安全日志；`auditLog()` 提供最近事件的程序化访问。

## 许可与来源

本库为任务交付的原创 C++17 实现；线格式常量依据 TCG Storage Architecture
Core Specification v2.01、TCG Opal SSC v2.01 与 TCG Opal Family Test Cases
中公开的头部布局与令牌编码核对。
