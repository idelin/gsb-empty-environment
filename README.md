终端安全守护进程依赖 Linux `fanotify` 权限事件（`FAN_OPEN_PERM`、`FAN_OPEN_EXEC_PERM`、`FAN_ACCESS_PERM`）在内核放行文件访问前完成同步拦截。但在高并发多容器环境下，若仲裁引擎未妥善处理事件队列背压、响应描述符错配、挂载命名空间（Mount Namespace）标记冲突或重入死锁，恶意进程便可通过制造文件替换竞态、洪泛权限事件触发默认放行，或诱导守护进程响应错误的事件句柄来绕过执行拦截。请为安全事件代理宿主设计并实现一个可集成的 C++17 权限事件仲裁库。

该库负责解析二进制 `fanotify_event_metadata` 流及紧随其后的扩展信息记录（如 `FAN_EVENT_INFO_TYPE_FID` / `DFID_NAME`），严格验证 `event_len` 与 `metadata_len` 的对齐关系、版本号（`FANOTIFY_METADATA_VERSION`）以及剩余缓冲区边界，防范畸形长度导致的越界读取或死循环。核心仲裁状态机需追踪所有挂起的权限请求：每条挂起事件绑定单调事件票据、挂载点 ID、inode 世代号（generation）、发起进程 PID 与掩码类型；当策略回调返回 `FAN_ALLOW`、`FAN_DENY` 或带审计位（`FAN_AUDIT`）的组合裁决时，库须核验目标事件仍处于挂起态、句柄未被重复应答且未因路径重命名导致 inode 世代漂移。针对高危场景，必须实现三项防护：检测守护进程自身 PID 触发的权限事件并按配置执行防重入短路以免死锁；当待仲裁队列超出安全水位或单条事件超过硬超时阈值时，必须按策略执行故障关闭（fail-closed，拒绝放行）并记录明确原因，严禁静默降级为放行；支持按挂载点、文件系统与单文件三级标记的忽略掩码（`ignored_mask`）与 `FAN_MARK_IGNORED_SURV_MODIFY` 语义结算，文件被修改后自动清除非持久忽略位。

代码基于 C++17 标准库编写，不引入外部系统头文件或第三方依赖，提供 CMake 构建文件与详尽的单元自测。测试用例应涵盖合法权限事件流解析与批量裁决、FID 扩展记录边界越界拒绝、重复应答与非法裁决掩码拦截、文件修改后忽略掩码失效复检、队列溢出及超时的故障关闭行为，以及守护进程自触发重入防死锁场景。

## 实现概览

`gsb::fanotify` 是一个可嵌入安全代理宿主的 C++17 静态库，不直接调用 `fanotify_init`/`fanotify_mark`/`write`，而是由宿主负责从 fanotify fd 读取字节流、把裁决响应写回 fanotify fd。这样可以在普通 Linux 宿主和本仓库的 macOS 测试环境中编译同一套核心逻辑。

主要组件：

- `include/gsb/fanotify_arbitrator.hpp`：公共 API、线协议常量、数据模型、时钟、响应汇、身份表、忽略掩码表和仲裁器。
- `src/fanotify_arbitrator.cpp`：小端字节流解析、FID/DFID_NAME 边界校验、票据状态机、重复应答/错配/世代漂移校验、超时与队列故障关闭、忽略掩码结算和审计记录。
- `tests/test_fanotify_arbitrator.cpp`：无第三方框架的单元自测，共 9 个场景、1260 项断言检查。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

启用 AddressSanitizer + UndefinedBehaviorSanitizer：

```sh
cmake -S . -B build-san -DGSB_ENABLE_SANITIZERS=ON
cmake --build build-san --parallel
ctest --test-dir build-san --output-on-failure
```

在当前 macOS 工具链环境中，若 `/usr/bin/ar` 是触发 `xcode-select` 的垫片，CMake 会自动回退到 `/Library/Developer/CommandLineTools/usr/bin/ar`；也可以显式传入 `-DCMAKE_AR` 和 `-DCMAKE_RANLIB`。

## 集成流程

```cpp
#include "gsb/fanotify_arbitrator.hpp"

using namespace gsb::fanotify;

ManualClock clock;                 // 生产环境可使用 SystemClock
VectorResponseSink sink;           // 宿主可实现 IResponseSink，直接 write 到 fanotify fd
ArbitratorConfig config;
config.daemon_pid = host_self_pid; // 由宿主通过 getpid()/Linux 接口获得
config.max_pending = 4096;
config.hard_timeout_ms = 250;

Arbitrator arbitrator(config, clock, sink);

// 宿主根据 /proc/self/mountinfo、name_to_handle_at 或自有容器元数据
// 登记 event_fd/FID 到 (namespace_id, mount_id, fsid, inode, generation)。
arbitrator.identities().registerDescriptor(event_fd, identity);

arbitrator.ignores().addFileIgnore(
    namespace_id, mount_id, fsid, inode,
    FAN_OPEN_PERM, /*survive_modify=*/false, "cache");

arbitrator.setPolicy([](const EventRecord& event) -> Verdict {
    if (is_allowed_by_policy(event)) {
        return Verdict::allow("policy allow", /*audit=*/true);
    }
    return Verdict::deny("policy deny", /*audit=*/true);
});

std::vector<std::uint8_t> buffer(read_fanotify_fd());
ProcessSummary summary = arbitrator.process(buffer);

for (const ResponseMessage& response : sink.messages) {
    std::array<std::uint8_t, 8> wire = response.encodeFanotifyResponse();
    // write(fanotify_fd, wire.data(), wire.size());
}
```

异步策略也可以先返回 `Verdict::deferred()`，稍后用单调票据调用 `arbitrator.respond(ticket, verdict)`。带 `EventHandle` 或 `respondWithDescriptor` 的接口会同时校验响应 fd 与绑定时的 inode generation。

生产宿主应在事件循环定时器中周期性调用 `arbitrator.expireTimeouts()`；每次 `process()` 开始时也会使用注入的时钟先清扫已超过硬超时的事件。测试中使用 `ManualClock` 可确定性地推进时间。

## 安全语义

- 解析器要求版本为 `FANOTIFY_METADATA_VERSION`（3），固定元数据长度为 24 字节，并逐项检查 `event_len`、`metadata_len`、扩展记录长度和缓冲区剩余边界；所有前进长度均严格为正，畸形流不会导致越界读取或无限循环。
- FID/DFID/DFID_NAME 记录会继续校验 `fsid`、内嵌 `struct file_handle` 的 `handle_bytes`、不透明句柄边界以及 DFID_NAME 的 NUL 终止和记录尾部。
- 每张挂起事件绑定单调 ticket、PID、掩码、内核 event fd、挂载命名空间/挂载点/文件系统/inode 身份和 generation。
- 裁决只接受恰好包含 `FAN_ALLOW` 或 `FAN_DENY`、可叠加 `FAN_AUDIT` 的掩码；未知位、同时允许和拒绝、仅审计位都会被拦截，并改为向正确事件句柄发送 `FAN_DENY`。
- 重复票据、非 Pending 状态、错误响应描述符、错误 generation 和世代漂移均不会重复发送响应；竞态漂移按故障关闭处理。
- 守护进程自身 PID 的事件默认立即 `FAN_DENY` 短路，也可配置为 `FAN_ALLOW` 或 `Ignore`；策略回调内再次投递自身事件时使用递归互斥，避免同线程重入死锁。
- Pending 数达到 `max_pending` 安全水位，或事件年龄达到 `hard_timeout_ms`，都会记录明确原因并发送 `FAN_DENY`；不存在静默放行路径。
- `IgnoreRegistry` 支持 Mount、Filesystem、File 三级 `ignored_mask` 匹配。文件级非持久忽略规则在 `notifyFileModified()` 后失效；设置 `FAN_MARK_IGNORED_SURV_MODIFY` 对应 `survive_modify=true` 的规则会保留。
- Mount Namespace 标识是挂载/文件标记键的一部分；同一数值 mount ID 在不同 namespace 下不会串用，重复注册同一 `(namespace, mount)` 但 fsid/path 冲突会被报告。

## 测试映射

- 合法 `FAN_OPEN_PERM` / `FAN_OPEN_EXEC_PERM` + `DFID_NAME` 流解析、批量策略裁决和 8 字节响应编码。
- 截断元数据、错误版本、错误长度、扩展头/记录越界、FID `handle_bytes` 越界、名称未终止，以及 500 轮随机变异流终止性测试。
- 首次应答、重复应答、错误 fd/generation 句柄、非法裁决掩码和策略返回未知位。
- Mount/Filesystem/File 三级忽略、修改后非持久位清除、`SURV_MODIFY` 持久位复检和跨 namespace 隔离。
- 队列水位溢出、99ms/100ms 超时边界、超时后重复应答拦截和下一批处理时自动清扫。
- 普通 generation 漂移、原子替换/重命名竞态后的 fail-closed。
- 守护进程 PID 默认拒绝、可配置允许/忽略，以及策略回调内递归处理自身事件的防死锁路径。
