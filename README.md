企业密钥管理服务（KMS）与安全模块网关采用 OASIS KMIP v2.1 二进制 TTLV 协议管控主体鉴权与密钥生命周期。若解包、授权或状态流转存在缺陷，攻击者可构造非零填充或深层嵌套干扰解析、将已销毁（`Destroyed`）或已泄露（`Compromised`）密钥复活回 `Active`、在 `Protect Stop Date` 后继续签发密文或签名、借 `Re-key` 扩大 `Cryptographic Usage Mask` 越权，或在批处理失败时遗留半提交状态。

供企业密钥网关核心引擎嵌入调用，以纯 C++17 标准库编写零外部依赖的 KMIP v2.1 TTLV 解析与生命周期授权仲裁库。编解码层按大端序处理 8 字节头（3 字节 Tag `0x4200xx`、1 字节 Item Type、4 字节未填充 Length）及 8 字节补齐值域，支持 `Structure(0x01)` 至 `Interval(0x0A)` 全部 10 类标量与复合类型；拒收非法标量长度、非零填充、超深嵌套、重复单值 Tag 与尾随字节。状态机实施单向迁移矩阵（`Pre-Active(1)`、`Active(2)`、`Deactivated(3)`、`Compromised(4)`、`Destroyed(5)`、`Destroyed Compromised(6)`），禁绝终态复活与逆向跃迁；`Revoke` 按原因迁至 `Deactivated` 或 `Compromised` 并强制 `Compromise Occurrence Date <= Compromise Date`。用途仲裁器按 `Cryptographic Usage Mask`（`Sign`/`Verify`/`Encrypt`/`Decrypt`/`Wrap`/`Unwrap`/`Derive`/`MAC`）与 `Activation`/`Process Start`/`Protect Stop`/`Deactivation` 时间戳判权：保护类仅限 `Active` 且时钟在 `[Activation, min(ProtectStop, Deactivation))`；处理类在 `Active`（`now >= ProcessStart`）放行，`Deactivated` 仅在策略允许只读处理时放行，其余状态一律拒止。鉴权与批处理层调宿主凭据回调核验主体与对象 ACL，`Re-key` 生成不可提权的新密钥并建 `Previous`/`Next` 链接，支持 `Stop` 与 `Undo` 回滚。交付头文件、实现、CMake 与测试，覆盖 TTLV 编解码、状态迁移与非法复活、时间窗越界、`Re-key` 提权阻断与 `Undo` 回滚。

---

## 交付实现：`kmip_guard`

上述规格已实现为纯 C++17 标准库（零第三方依赖），静态库目标 `kmip_guard`，命名空间 `kmip_guard`，可直接嵌入企业密钥网关核心引擎。

### 目录结构
- `include/kmip_guard/kmip_tags.hpp`：TTLV 类型码 `0x01..0x0A`、`0x4200xx` Tag 常量、State/RevocationReason/LinkType/Operation 枚举值。消息骨架锚点（`RequestMessage=0x420001`、`BatchCount=0x42000D`、`BatchItem=0x42000F`、`Operation=0x42005C`、`RequestPayload=0x420079`、`TemplateAttribute=0x420091`、`UniqueIdentifier=0x420094`）取自 OASIS KMIP Use Cases/规范公开向量。
- `include/kmip_guard/ttlv.hpp` + `src/ttlv.cpp`：大端 TTLV 严格编解码。8 字节头（3B Tag + 1B Type + 4B 未填充 Length），值域按 `(8-Length%8)%8` 补零；fail-closed 校验非法类型/标量长度/布尔取值/UTF-8、非零填充、嵌套深度、重复单值 Tag、尾随字节与超长 Length。
- `include/kmip_guard/types.hpp` + `src/types.cpp`：`KeyState(1..6)`、8 位 `UsageFlag`/`UsageMask`、`RevokeReason`、`Link`、`KeyRecord`、默认密钥材料生成器。
- `include/kmip_guard/state_machine.hpp` + `src/state_machine.cpp`：显式单向迁移矩阵、`Activate`/`Revoke`/`Destroy`、`Compromise Occurrence Date <= Compromise Date` 不变量。
- `include/kmip_guard/policy.hpp` + `src/policy.cpp`：`UsageArbiter` 时间窗/状态/掩码仲裁与 `PolicyConfig`（Deactivated 只读处理开关，默认安全关闭）。
- `include/kmip_guard/auth.hpp` + `src/auth.cpp`：宿主 `CredentialVerifyCallback` 与 `AclCheckCallback`、`AuthGateway` 组合闸门、`MemoryAcl` 与 `StaticCredentialVerifier`（测试/示例/小规模嵌入可用）。
- `include/kmip_guard/key_store.hpp` + `src/key_store.cpp`：线程安全 `KeyStore`、`planRekey` 与 `enforceNonEscalatingMask`（后继掩码必须是前驱子集，扩张在任何写入前拒绝）。
- `include/kmip_guard/batch.hpp` + `src/batch.cpp`：`BatchSession` 每写前镜像日志、单项 savepoint、`requestStop()`、`undo()` 逆序回滚；`runBatch` 提供 stop-on-error 与原子回滚策略。
- `include/kmip_guard/message_codec.hpp` + `src/message_codec.cpp`：域模型与 KMIP TTLV `RequestMessage/BatchItem/RequestPayload/属性` 互转、`dumpTtlvTree` 诊断。
- `tests/`：自带极小测试框架（无外部框架），41 个用例注册为 7 个 CTest 目标；`examples/gateway_demo.cpp` 为端到端演示。

### 构建与测试
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure      # 7 个 CTest 目标全部通过
./build/kmip_guard_tests                          # 41/41 用例
./build/kmip_guard_tests ttlv                    # 按套件名过滤
./build/kmip_demo                                 # 编解码/判权/Re-key/Undo 全流程演示
cmake --install build --prefix /path/to/install   # 安装头文件与 libkmip_guard.a
```

CMake 在 macOS 上若发现 PATH 的 `ar/ranlib` 是 `xcode-select` 占位程序，会自动改用 `/Library/Developer/CommandLineTools/usr/bin` 下的真实归档工具；Linux/其他平台使用默认 binutils。

### 威胁 → 控制映射
| 攻击面 | 库内控制 | 测试 |
| --- | --- | --- |
| 非零填充 / 非法标量长度 / 非法类型 / 非法 UTF-8 | `ttlv` 逐项校验并抛 `TtlvParseError`（带偏移与 kind） | `ttlv.rejects_*` |
| 超深嵌套干扰解析 | `ParseOptions::maxDepth`（默认 64）递归深度上限 | `ttlv.rejects_deep_nesting` |
| 重复单值 Tag | 兄弟 Tag 去重，仅 `BatchItem/BatchResult/Link` 等登记为可重复 | `ttlv.rejects_duplicate_*` |
| 尾随字节 / 截断 / 超长 Length | 整缓冲消费、边界与长度上限检查，拒绝巨型分配 | `ttlv.rejects_trailing_*` |
| `Destroyed`/`Destroyed Compromised`/`Compromised` 复活或逆向跃迁 | 显式单向矩阵，终态无出边，`LifecycleError::IllegalTransition` | `state.*` |
| Revoke 日期倒挂 | `Compromise Occurrence Date <= Compromise Date`，违例在变更前抛出且记录不变 | `state.revoke_*`、`batch.failure_*` |
| `Protect Stop`/`Deactivation` 后签发 | 保护类半开区间 `[Activation, min(ProtectStop, Deactivation))`，边界 `==` 即拒 | `policy.protection_*` |
| `Process Start` 前处理 / Deactivated 越权处理 | 处理类 `now >= ProcessStart`；Deactivated 仅在策略显式放行只读时通过 | `policy.processing_*`、`policy.deactivated_*` |
| `Re-key` 扩大 Usage Mask | `enforceNonEscalatingMask` 拒绝任何新增位/未建模高位，规划阶段失败零写入，并建 `Previous/Next` 链接 | `rekey.*`、`batch.rekey_*`、`message.ttlv_batch_*` |
| 批处理半提交 | 单项 savepoint + 写前镜像日志；失败自动回滚/`Undo()` 逆序恢复；`Stop` 协作中断 | `batch.failure_stops_*`、`batch.cooperative_stop_*`、`rekey.successful_*undo*` |
| 主体伪造 / 对象越权 | 每次操作经宿主凭据回调与对象 ACL 回调（`AuthGateway::gate`） | `rekey.acl_denied_*`、`batch.per_object_acl_*` |

### 快速嵌入示例
```cpp
#include <kmip_guard/kmip_guard.hpp>
using namespace kmip_guard;

KeyStore store;
KeyRecord key; key.id = "k1"; key.state = KeyState::Active;
key.usageMask = kUsageMaskAll;
key.activationDate = key.processStartDate = 1'700'000'000;
key.protectStopDate = 1'700'000'000 + 30 * 86400;
store.upsert(key);

StaticCredentialVerifier creds({{"svc", "token"}});
MemoryAcl acl; acl.grantAll("svc", "*");
AuthGateway auth(creds.callback(), acl.callback());
BatchSession session(store, auth);

BatchItemRequest req;
req.operation = BatchOperation::AuthorizeUse;
req.objectId = "k1";
req.useOperation = UsageFlag::Sign;
req.nowSeconds = 1'700'000'100;
ItemResult result = session.executeItem(req, Credential{"svc", "token"});
// result.ok == true；若时钟越过 ProtectStop，则 errorCode == "AfterProtectStop"。
```

### 约定与边界
- 时间戳统一为 KMIP Date-Time 的 POSIX 秒；`kNoTimestamp = INT64_MAX` 表示属性缺失，仲裁时按无界处理。
- 八位用法位按任务列举顺序赋位（`Sign=1<<0 … MAC=1<<7`）；保护类掩码 `0xD5`（Sign/Encrypt/Wrap/Derive/MAC），处理类掩码 `0x2A`（Verify/Decrypt/Unwrap）。
- TTLV 编解码器对 Tag 完全通用（保留任意 24 位 Tag，含 KMIP 2.1 扩展 `0x4201xx`）；仅按任务范围接受 Item Type `0x01..0x0A`。
- `KeyStore` 容器内部加锁；`BatchSession` 是单批事务上下文（其日志非线程共享），`stopRequested` 为原子标志，可由宿主线程协作请求停止。
- 库不内置密码学运算：`KeyRecord::keyMaterial` 与 `KeyMaterialGenerator` 仅承载/生成密钥材料占位，生产部署应通过回调接入 HSM/宿主 RNG 与真实 KMIP 凭据/ACL 后端。
