# ARM64 CCA 离线隔离核验库（`cca_verify`）

面向 ARM 机密计算架构（ARM64 CCA）RMM 状态快照与 RMI 操作日志的**离线形式化隔离核验**静态库。纯 C++17、零第三方依赖，使用
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译。

核验目标是阻断不可信 Non-Secure 宿主机的以下攻击面：

- 把 `NS` 物理页冒充为 Protected `RAM` 注入 Realm；
- 在多个 Realm 之间复用同一 `REALM` 颗粒（Granule）或 `VMID`；
- 通过非法 RMI 状态转换静默覆写已初始化的 `RAM` 页；
- 让 `REC`/`RD`/`RTT` 元数据页被映射为客机可写数据页。

## 目录结构

```
include/cca_verify/
  types.h               公共枚举、描述符、错误码与物理读回调
  gpt.h                 GPT/PAS 4 KiB 颗粒状态表
  rtt.h                 RTT 表项 64 位编码与解码
  snapshot_verifier.h   静态快照核验入口（GPT + RD/REC + RTT）
  rmi_replay.h          RMI 事件流重放核验入口
src/                    静态库实现
tests/                  零依赖单元测试与物理内存模拟夹具
CMakeLists.txt          静态库 cca_verify 与测试目标 cca_verify_tests
```

## 公共接口

### GPT / PAS

`cca_verify::Gpt` 以 4 KiB 颗粒为粒度记录 `Pas::kNs / kRealm / kRoot /
kSecure`；未显式登记的颗粒按复位默认 `PAS_NS` 处理。

### 静态快照核验

```cpp
cca_verify::Snapshot snap{&gpt, realms};
cca_verify::SnapshotVerifier verifier(snap, read_phys);
cca_verify::VerificationError err = verifier.Verify();
if (!err.ok()) { /* err.code + err.message 定位违规 */ }
```

`PhysReadFn` 由嵌入方提供，按物理地址读出 4 KiB RTT 页内容，从而不绑定
任何具体内存后端。

### RMI 重放核验

```cpp
cca_verify::RmiReplayer replayer(config, &gpt);
auto err = replayer.Replay(events);   // 首个非法转换即停止
```

## 强制不变式

### 1. PAS 委派与 RD/REC 唯一归属

- `RD.ipa_bits` 必须落在 `[32, 48]`，RTT 层级（3 或 4）必须足以覆盖；
- 所有 Realm 的 `vmid` 全局唯一；
- `RD`、每个 `REC` 及其全部 `aux`、根/子 `RTT` 颗粒必须 4 KiB 对齐且严格
  处于 `PAS_REALM`；
- 全局颗粒归属表保证任意两个对象（`RD`/`REC`/`aux`/`RTT`/`DATA`，跨 Realm
  或同 Realm）绝不共享同一物理颗粒。

### 2. RTT 多级遍历与 HIPAS/RIPAS

- 按 `ipa_bits` 顶位划分：顶位为 0 是受保护 IPA，顶位为 1 是非受保护 IPA；
- 支持页映射与块映射，校验输出 PA 自然对齐、保留位清零、表项组合合法；
- 每张子 RTT 页必须为 `PAS_REALM` 且归属当前 Realm；
- 受保护 IPA 的 `ASSIGNED` 目标必须为 `PAS_REALM`，单 Realm 内禁止双 IPA
  别名指向同一 PA，且元数据颗粒不得被当作客机数据页映射；
- 非受保护 IPA 严禁 `RIPAS_RAM`；其 `ASSIGNED` 目标必须严格为 `PAS_NS`，
  从而阻断指向 `PAS_REALM/ROOT/SECURE` 的越权映射；
- 任何超出 `ipa_bits` IPA 空间的有效表项都被拒绝。

### 3. RMI 状态转换矩阵（重放）

| 事件 | 关键前置条件 | 后置状态 |
| --- | --- | --- |
| `GRANULE_DELEGATE` | 目标未处于 `PAS_REALM`、4 KiB 对齐 | GPT 置 `PAS_REALM` |
| `DATA_CREATE` | `RD==NEW`，槽位 `(UNASSIGNED, EMPTY/RAM)`，PA 已委派且未绑定 | `(ASSIGNED, RAM)`，绑定 PA |
| `DATA_CREATE_UNKNOWN` | 仅填充 `RIPAS_EMPTY` 槽位（NEW/ACTIVE 均可） | `(ASSIGNED, EMPTY)`，绑定 PA |
| `DATA_DESTROY` | 槽位 `ASSIGNED` 且调用方拥有该 PA | `(UNASSIGNED, DESTROYED)`，释放 PA |
| `RTT_INIT_RIPAS` | `RD==NEW`，槽位未 `ASSIGNED` | `(UNASSIGNED, RAM)` |
| `RTT_MAP_UNPROTECTED` | 非受保护 IPA，目标严格 `PAS_NS`，槽位空闲 | `(ASSIGNED, EMPTY)` |
| `REALM_ACTIVATE` | 未激活，且不存在 `(UNASSIGNED, RAM)` 残留 | `RD=ACTIVE` |

重复委派、跨 Realm PA 窃取、对已 `ASSIGNED` 槽位覆写、ACTIVE 下非法
`DATA_CREATE`/`INIT_RIPAS`、越界 IPA 等都会返回对应的精确错误码。

## RTT 表项编码

核验器消费自包含的 64 位描述符（架构 RTT 描述符的可移植抽象）：

```
bit[1] valid ; bit[2] leaf ; bit[3] HIPAS_ASSIGNED ; bit[4] RIPAS_RAM
bits[51:12] 输出物理地址（4 KiB 对齐）；其余位保留且必须为零
全零字 = 空/无效描述符
```

## 构建与测试

```bash
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

产物为静态库 `libcca_verify.a` 与测试可执行文件 `cca_verify_tests`。

在部分 macOS 环境中 `/usr/bin/ar` 是依赖 `xcode-select` 的垫片；若默认归档
失败，可显式指定 Command Line Tools 自带工具：

```bash
cmake -S . -B build \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

## 测试覆盖

25 个零依赖用例（54 条断言），包含双 Realm 合法 GPT + RD/REC + 4 级 RTT
（含块映射）、3 级 RTT/32 位 IPA 与完整 RMI 迁移日志的全量通过路径，以及
全部要求的攻击场景：VMID 复用、`PAS_REALM` 颗粒跨 Realm 复用、受保护 IPA
映射 `PAS_NS`、非受保护 IPA 越权映射 `PAS_REALM`、单 Realm 双 IPA 别名、
元数据页被当数据页、块地址未对齐、保留位/越界、ACTIVE 下非法
`DATA_CREATE` 覆写 `RAM` 等。
