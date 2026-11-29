# capaudit

嵌入式容器准入策略用的 C++17 Linux capabilities(7) 核验库。零第三方依赖，仅使用 C++
标准库；在 `-std=c++17 -Wall -Wextra -Wconversion -Werror`（以及更严格的
`-Wsign-conversion -Wpedantic -Wshadow -Wold-style-cast`）下零告警编译。

## 能力范围

- 64-bit 权能集与五组进程集合：`pI`（Inheritable）、`pP`（Permitted）、`pE`
  （Effective）、`pA`（Ambient）、`pB`（Bounding），覆盖 `CAP_CHOWN=0` 至
  `CAP_CHECKPOINT_RESTORE=40`。
- 小端序 `security.capability` 载荷解析/编码：12-byte v1（策略拒绝）、20-byte
  VFS Cap v2、24-byte v3，含 magic/revision、`fI`、`fP`、`fE` 有效位，以及 v3
  `rootid` 的用户命名空间映射。
- 完整 execve(2) 变换公式：
  - `P'(ambient)   = file_privileged ? 0 : P(ambient)`
  - `P'(permitted)  = (P(inheritable) & F(inheritable)) | (F(permitted) & P(bounding)) | P'(ambient)`
  - `P'(effective)  = F(effective) ? P'(permitted) : P'(ambient)`
  - `P'(inheritable) = P(inheritable)`，`P'(bounding) = P(bounding)`
- 特殊分支：`NO_NEW_PRIVS`、`SECBIT_NOROOT`、`SECBIT_NO_SETUID_FIXUP`、
  `SECBIT_KEEP_CAPS`、setuid-root/root 进程的 legacy 全集合分支，以及
  `prctl(PR_CAP_AMBIENT_RAISE)` 与 root→非 root 的 `setuid(2)` 权能固定。
- 凭证不变式核验：`pE ⊆ pP`、`pA ⊆ pP`、`pA ⊆ pI`、（可选）`pP ⊆ pB`、特权镜像
  必须清空 `pA`、`NO_NEW_PRIVS=1` 禁止拓宽 `pP`，并拒绝畸形/长度错误的二进制数据。
- 有界 BFS 可达性搜索：多跳 `execve` + ambient raise + inheritable raise 组合，检出
  高危权能（默认 `CAP_SYS_ADMIN/CAP_SYS_PTRACE/CAP_DAC_READ_SEARCH/CAP_SYS_MODULE/
  CAP_BPF/CAP_SETUID`）的完整触发链，并分类 setuid-root 全集合、文件权能授予、
  `fI+pI` 意外授予、ambient 经无特权二进制传递、v3 rootid 跨命名空间越权。

## 目录结构

- `include/capaudit/`：公开头文件
  - `capabilities.hpp`：权能常量与 `CapSet`
  - `vfs_caps.hpp`：`security.capability` 解析/编码
  - `credentials.hpp`：`ProcCreds`/`FileCreds`/securebits/命名空间/不变式
  - `execve.hpp`：execve、ambient raise、setuid 模拟器
  - `reachability.hpp`：有界可达性搜索与报告
- `src/`：库实现
- `tests/capaudit_test.cpp`：自包含单元测试（无外部测试框架）
- `examples/policy_demo.cpp`：策略控制面集成示例

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

也可直接调用编译器（不依赖静态归档器）：

```sh
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
  -Iinclude src/*.cpp tests/capaudit_test.cpp -o capaudit_test
./capaudit_test
```

> 当前沙箱内系统 `ar`/`libtool` 为需要完整 Xcode 的存根，因此 CMake 使用 `OBJECT`
> 库直接链接目标文件；在具备完整工具链的环境中可改回 `STATIC` 库，源码无需改动。

## 最小用法

```cpp
#include "capaudit/reachability.hpp"
using namespace capaudit;

ProcCreds start = ProcCreds::unprivileged();
std::vector<FileCreds> images{FileCreds::setUidRoot("/usr/bin/launcher")};
SearchReport report = runReachability(start, images);
bool vulnerable = report.vulnerable();        // 完整链路在 report.findings
```

## 单元测试覆盖

标准 execve 公式、bounding 限制、`NO_NEW_PRIVS` 阻断与合法继承/ambient 例外、
`SECBIT_NOROOT` 生效对比（含 root 与 v3 非 root 归属）、多跳 `pI+fI` 与 Ambient
提权链检出、畸形 v2/v3 载荷拦截、v3 rootid 跨命名空间与未映射处理、进程不变式违例，
以及 `SECBIT_KEEP_CAPS`/`SECBIT_NO_SETUID_FIXUP` 的 setuid 固定行为。
