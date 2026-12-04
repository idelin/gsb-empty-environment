# PEF SVM 物理页归属状态机

`pef_page_ownership` 是一个可嵌入虚拟机监控器/Ultravisor 裁决路径的 C++17 库，只使用 C++ 标准库。它为 IBM POWER Protected Execution Facility 风格的 64 KiB 客户机物理页维护归属、状态、宿主机真实帧号、LPID、单调纪元和认证摘要，并对关键超调用进行集中裁决。

本库是**归属与状态裁决层**：实际的 AES/认证加密、64 KiB 清零、页表映射和物理内存搬运仍由 Ultravisor/平台加密服务完成；本库通过请求证据、摘要回调、帧索引、票据和互斥状态机决定操作是否允许，并在完整性攻击命中时隔离页面。

## 文件结构

- `include/pef/page_ownership_monitor.hpp`：公共类型、错误码、请求/结果、审计事件和 `PageOwnershipMonitor`。
- `src/page_ownership_monitor.cpp`：状态机、帧/票据索引、并发控制和内置 SHA-256 摘要实现。
- `tests/test_page_ownership.cpp`：无外部依赖的单元测试与攻击场景。
- `CMakeLists.txt`：静态库、测试可执行文件和 CTest 目标。

## 构建与测试

推荐使用 CMake：

```sh
cmake -S . -B "$TMPDIR/pef-build" -DCMAKE_BUILD_TYPE=Debug
cmake --build "$TMPDIR/pef-build" --parallel 4
ctest --test-dir "$TMPDIR/pef-build" --output-on-failure
```

也可以直接编译测试：

```sh
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Werror \
  -Iinclude \
  src/page_ownership_monitor.cpp \
  tests/test_page_ownership.cpp \
  -o "$TMPDIR/pef_page_ownership_tests"
"$TMPDIR/pef_page_ownership_tests"
```

库本身可编译为目标 `pef_page_ownership`，或直接将 `src/page_ownership_monitor.cpp` 加入 VMM 工程。

## 页面状态

| 状态 | 含义 | 关键约束 |
| --- | --- | --- |
| `Normal` | 已登记的普通客户机页 | 可按 VMM 策略建立宿主机映射 |
| `SecurePrivate` | ESM 后归属于指定 SVM 的加密私有页 | 宿主机映射被拒绝；可清零、共享、钉住或迁出 |
| `Shared` | 经目标 SVM 显式发起并完成清零后的共享页 | 允许宿主机映射；解除全部映射后才能取消共享 |
| `PagingOut` | 已接受迁出并绑定纪元/摘要票据 | 并发迁出被拒绝；只能凭正确票据和证据迁回 |
| `Pinned` | 物理帧处于钉住租约 | 阻止共享、迁出和迁回；释放后恢复钉住前状态 |

主要迁移：

```text
registerPage(Normal/Private)
  └─ enterSecureMode(LPID)
       已登记 Private 页: Normal -> SecurePrivate，纪元初始化为 0

SecurePrivate
  ├─ clearPrivateContent() -> 记录 64 KiB 全零证据
  │    └─ sharePage(caller == target LPID) -> Shared
  │         ├─ mapHostPage() 允许
  │         └─ unmapHostPage()/unmapAllHostPages()
  │              └─ unsharePage() -> SecurePrivate
  ├─ pinPage() -> Pinned；unpinPage() -> 原状态
  └─ pageOut() -> PagingOut，epoch 递增并生成 OutboundTicket
       └─ pageIn(正确 epoch/digest/ticket/frame) -> SecurePrivate

任何 DigestMismatch / EpochRollback / EpochMismatch / CrossLpidReuse /
TicketConsumed / FrameMismatch 命中后，页面写入 AnomalyRecord 并进入
隔离状态；后续该页操作返回 AnomalyQuarantined。
```

## Ultravisor 超调用映射

头文件 `pef::hypercall` 定义了对应 ABI 常量：`UV_ESM = 0xF110`、`UV_PAGE_IN = 0xF128`、`UV_PAGE_OUT = 0xF12C`、`UV_SHARE_PAGE = 0xF130`、`UV_UNSHARE_PAGE = 0xF134`。

| 超调用/事件 | 本库入口 | 裁决要点 |
| --- | --- | --- |
| `UV_ESM` | `registerSvm()`、`registerPage(..., RegistrationIntent::Private)`、`enterSecureMode()` | 仅转换该 LPID 下登记为私有的 `Normal` 页 |
| `UV_PAGE_OUT` / `H_SVM_PAGE_OUT` | `pageOut(PageOutRequest)` | GPA 必须为 64 KiB 对齐；拒绝 `Shared`、`Pinned`、活动 `PagingOut`；校验目标帧未被其他页占用；绑定新纪元、帧、票据和认证摘要 |
| `UV_PAGE_IN` / `H_SVM_PAGE_IN` | `pageIn(PageInRequest)` | 校验票据归属、源帧、纪元单调性、票据消费状态、密文摘要和认证摘要；失败立即标记异常 |
| `UV_SHARE_PAGE` | `clearPrivateContent()` + `sharePage()` | `caller_lpid` 必须等于 `target_lpid` 且等于页面 LPID；必须先记录完整清零证据 |
| `UV_UNSHARE_PAGE` | `unmapHostPage()`/`unmapAllHostPages()` + `unsharePage()` | 仍有宿主机映射时返回 `HostMappingStillPresent` |
| 宿主机映射尝试 | `mapHostPage()` | `SecurePrivate` 及其私有前置状态的 `Pinned` 页返回 `HostMappingDenied`；同一物理帧绑定到不同页返回 `DuplicateHostFrame` |
| 并发迁出 | 互斥状态迁移 + `PagingOut` 检查 | 多个线程同时 `pageOut()` 时仅一个成功，其余得到 `ConcurrentPageOut` |

## 摘要与密码学集成

`Digest` 为 32 字节。默认摘要函数 `defaultPageAuthenticationDigest()` 使用内置 SHA-256，对域分隔后的规范绑定记录计算摘要，字段包括 LPID、GPA、源帧、目标帧、纪元、票据 ID 和密文摘要。

生产集成应通过构造函数注入平台认证函数，例如 Ultravisor 的 HMAC/AES-GCM 或硬件认证结果：

```cpp
pef::DigestFunction authenticator =
    [&crypto](const pef::PageAuthenticationBinding& binding) -> pef::Digest {
        return crypto.authenticate(binding);
    };
pef::PageOwnershipMonitor monitor(authenticator, audit_sink);
```

`pageOut()` 返回的 `OutboundTicket` 保存应随迁出密文保存的纪元和摘要；`pageIn()` 必须提供同一票据中的值。跨 LPID 复用旧票据或旧密文摘要会同时通过票据所有者索引和密文摘要索引检测。

## 线程模型与审计

所有共享索引和页面记录由监视器内部互斥量保护；公共方法可从多个 VCPU/超调用线程并发调用。审计回调在状态变更点同步触发，适合写入环形日志或安全事件队列；回调中不应重入同一个 `PageOwnershipMonitor`，以免持锁路径产生意外重入。

`MonitorStats` 提供成功计数、宿主机映射拒绝、重复帧、竞态和异常计数；`AuditEvent` 提供有序审计记录。测试中的审计收集器可验证关键拒绝事件。

## 测试覆盖

`tests/test_page_ownership.cpp` 使用自研轻量断言，不依赖第三方框架，覆盖：

- SHA-256 已知向量和超调用号常量。
- ESM 私有页转换、重复 ESM、未知 LPID 和非法对齐。
- 迁出/迁回成功、纪元单调递增和票据消费。
- `Shared`、`Pinned`、`PagingOut`、`Normal` 上的迁出守卫与钉住租约。
- 非目标 SVM 发起共享、未清零共享、清零证据无效。
- 共享后宿主机映射、未解除映射取消共享、批量解映射后恢复私有。
- 宿主机越权映射私有页、未知帧映射、同一物理帧双重挂载和迁出目标帧冲突。
- 认证摘要篡改、密文摘要篡改、纪元回退、未来纪元不匹配和票据重放。
- 跨 LPID 复用旧票据与旧密文摘要。
- 16 线程同一页并发迁出竞态和 8 页并发迁出/迁回。
- 自定义摘要函数、LPID 隔离和未知页操作。

验证命令已在本机执行：CMake/CTest 全部通过，测试重复运行稳定；AddressSanitizer + UndefinedBehaviorSanitizer 和 ThreadSanitizer 构建均通过。

## 集成边界

该库不执行特权指令、不直接操作页表、不复制 64 KiB 页面，也不提供具体密钥管理。VMM/Ultravisor 适配层应在真实硬件完成加密、清零、映射和搬运后，将可验证证据传入本库；本库的裁决结果可作为超调用返回码和安全审计依据。
