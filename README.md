# Landlock ABI v1–v5 策略求值与核验引擎

零外部依赖的 C++17 静态仿真引擎，用于在容器运行时/沙箱编排器上线前，
建模 Linux Landlock 文件系统与 TCP 策略、多层 Domain 组合、路径符号链接
解析以及 `LANDLOCK_ACCESS_FS_REFER` 跨目录重命名/硬链接防逃逸判定。

本仓库不调用 Landlock 系统调用，而是把内核可见的策略语义实现为可嵌入、
可单元测试的库；所有源码均按
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。

## 目录

- `include/landlock/engine.hpp`：公开类型、ABI 常量、VFS、Domain 与引擎 API。
- `src/engine.cpp`：掩码校验、路径解析、多层交集、网络与 reparent 判定。
- `tests/test_landlock_engine.cpp`：无第三方框架的断言测试。
- `CMakeLists.txt`：静态库、严格编译选项与 CTest 目标。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以直接使用题目要求的编译标志：

```sh
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
  -Iinclude src/engine.cpp tests/test_landlock_engine.cpp \
  -o landlock_tests
./landlock_tests
```

在当前 macOS 工具链环境中，CMake 会在
`/Library/Developer/CommandLineTools/usr/bin/ar` 存在时自动使用该归档器，
避免 `/usr/bin/ar` 的 `xcode-select` 垫片失败；Linux 构建不受影响。

## ABI 位模型

文件系统位严格使用上游 UAPI 编号：

| ABI | 新增/支持范围 | 掩码 |
| --- | --- | --- |
| v1 | `EXECUTE` 到 `MAKE_SYM`，bit 0–12 | `0x1FFF` |
| v2 | 增加 `REFER`，bit 13 | `0x3FFF` |
| v3 | 增加 `TRUNCATE`，bit 14 | `0x7FFF` |
| v4 | FS 仍为 v3 集合；增加 `BIND_TCP`/`CONNECT_TCP` | FS `0x7FFF`，NET `0x3` |
| v5 | 增加 `IOCTL_DEV`，bit 15 | FS `0xFFFF`，NET `0x3` |

`checkFsMask()` / `checkNetMask()` 区分三类结果：

- `accepted`：已知且当前 ABI 支持的位；
- `unsupported_by_abi`：已知但该 ABI 版本不支持，Domain/规则构造时自动裁剪；
- `reserved_bits`：超出已定义位范围的保留/非法位，构造 Domain 或添加规则时抛出
  `PolicyError`。

## 多层 Domain 语义

`LandlockEngine` 按叠加顺序保存任意深度的 `Domain` 链。每个 Domain 拥有：

- 自己的 `abi`、`handled_access_fs`、`handled_access_net`；
- 绑定到虚拟 inode/目录的 FS 规则；
- 绑定到 TCP 端口的网络规则。

路径评估时：

1. 解析绝对路径并展开符号链接，得到最终 inode；
2. 在每个 Domain 内从目标 inode 沿父目录链向上遍历，OR 所有匹配规则的允许位；
3. 对每个请求位，只让声明处理该位的 Domain 参与；
4. 任一参与 Domain 缺少该位即拒绝，因此子层新增规则不能重新放开父层禁止项；
5. 没有任何 Domain 处理的位按 Landlock 兼容语义视为未限制，并在
   `PolicyDecision.managed=false` 中标记。

## 符号链接与受控根

`VirtualFileSystem` 建模目录、普通文件、符号链接、设备、FIFO 和 socket。
路径解析支持 `.`、`..`、绝对/相对符号链接目标和最多 40 次链接展开。

例如受控根 `/sandbox/root/allowed` 下的链接指向 `/outside/secret.txt` 时，
引擎会解析到受控根之外的 inode；该 inode 不匹配受控根规则，最终由处理
`READ_FILE` 的 Domain 拒绝。测试同时验证指向受控根内部的链接仍可正常放行。

## `REFER` 跨目录重命名/硬链接

`checkRename()` 与 `checkHardLink()` 在源父目录和目标父目录的 inode 不同时执行：

- 每个有 FS 策略的 Domain 必须在源父目录允许 `REFER` 和与源节点类型对应的
  `REMOVE_*`（仅 rename）；
- 每个 Domain 必须在目标父目录允许 `REFER` 和与源节点类型对应的 `MAKE_*`；
- ABI v1 或未获得 `REFER` 规则的 Domain 不能完成跨父目录 reparent；
- 收集源路径与目标路径在整条 Domain 组合后的全部 FS 权限集合，要求目标集合是
  源集合的子集；目标新增 `WRITE_FILE`、`EXECUTE`、`MAKE_*` 等权限时返回
  `EXDEV` 和 `extra_inherited_fs`；
- 同一父目录内 rename 不触发 `REFER`/跨目录子集检查，但仍检查
  `REMOVE_*` 与 `MAKE_*`。

## TCP 白名单与 ABI 降级

`checkTcpBind(port)` 和 `checkTcpConnect(port)` 按位执行相同的多层交集。
ABI v1–v3 的网络掩码自动裁剪为 0；若编排器仍声明 TCP 位，Domain 会记录
`unsupportedNetMask()`，且该层不成为 TCP 执行域。ABI v4/v5 支持精确端口
白名单，未列出的端口返回 `EACCES`。

## 嵌入示例

```cpp
landlock_sim::LandlockEngine engine;
auto& fs = engine.filesystem();
fs.createDirectory("/sandbox/root");
fs.createFile("/sandbox/root/secret.txt");

landlock_sim::DomainConfig config;
config.abi = 5;
config.handled_fs = landlock_sim::kFsAbi5Mask;
config.handled_net = landlock_sim::kNetKnownMask;
config.name = "plugin-domain";
engine.addDomain(config);
engine.addFsRule(0, "/sandbox/root",
    landlock_sim::kFsReadFile | landlock_sim::kFsReadDir);
engine.addTcpRule(0, landlock_sim::kNetBindTcp, 8080);

auto file_decision = engine.checkFsPath(
    "/sandbox/root/secret.txt", landlock_sim::kFsReadFile);
auto network_decision = engine.checkTcpBind(8080);
```

## 测试覆盖

`tests/test_landlock_engine.cpp` 包含 105 项断言，覆盖：

- ABI v1–v5 位编号、掩码裁剪、保留位拒绝和 ABI v4 网络边界；
- 三层嵌套 Domain 的允许交集、内层收紧和子层不能放开外层写权限；
- 跨目录 rename 将只读敏感文件移入可写/可执行宽目录的逃逸拦截；
- 安全的宽源到窄目标 rename/hard-link、同目录 rename、缺少 `REFER` 和 ABI v1
  跨目录拒绝；
- 符号链接跳出受控根及链接留在根内的正反例；
- TCP bind/connect 端口白名单、未授权端口和 ABI v3 无网络执行域降级；
- ABI v5 全部 16 个 FS 访问位及 `IOCTL_DEV`。

最近一次验证结果：CMake 严格构建通过，`ctest` 1/1 通过，直接严格标志编译的
测试二进制输出 `landlock engine unit checks: 105, failures: 0`。
