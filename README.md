# cpio_audit

可嵌入的 C++17 静态库，用于审计无压缩 Linux `initramfs`（CPIO SVR4
`newc`/`crc`）归档的结构合法性与安全策略。零第三方依赖，仅暴露头文件与
静态库接口，并以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译。

## 目录结构

- `include/cpio_audit/cpio_audit.hpp`：公共 API（`Audit`、`AuditResult`、
  `Finding`、`AuditConfig` 等）。
- `src/cpio_audit.cpp`：解析器与策略实现，编译为 `libcpio_audit.a`。
- `tests/`：自带极简断言框架与 CPIO 构造器，无需外部测试库。
- `CMakeLists.txt`：静态库与 `ctest` 目标。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

若环境中的 `ar`/`ranlib` 被 Xcode shim 拦截，可显式指定命令行工具链：

```sh
cmake -S . -B build \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

## 快速使用

```cpp
#include "cpio_audit/cpio_audit.hpp"

cpio_audit::AuditResult result = cpio_audit::Audit(blob);
if (!result.ok()) {
    for (const auto& finding : result.findings) {
        // finding.severity / finding.code / finding.offset / finding.path
    }
}
```

`AuditConfig` 默认即采用加固策略，也可按需覆盖关键路径、设备白名单、
SUID/SGID 白名单以及受保护/可写安全目录。

## 检测能力

- **严格头解析**：识别 `070701`/`070702` 魔数；13 个 8 字符十六进制字段
  仅接受 `[0-9a-fA-F]`；校验 `namesize >= 1`、NUL 结尾且无内嵌 NUL；头部与
  正文的 4 字节对齐填充必须全为 `\0`，任何越界一律拒绝；对 `070702`
  重算正文无符号字节和（mod `2^32`）并与 `check` 比对。
- **多段拼接**：在 `TRAILER!!!`（强制 `filesize == 0`）后仅允许全零填充，
  非零垃圾字节按走私处理；跨段维护 VFS，报告关键路径静默覆盖、目录被符号
  链接阴影劫持、`..` 路径穿越以及符号链接解析后越界/成环。
- **硬链接审计**：以 `(devmajor, devminor, ino)` 且 `nlink > 1` 分组，校验
  组内模式一致、仅允许最后一个成员携带正文、且别名不得跨越受保护与可写
  安全目录边界。
- **设备与特权位**：块/字符设备节点必须命中白名单（默认含 `/dev/null`
  1:3、`/dev/console` 5:1 等）；非白名单 SUID/SGID 普通文件一律拦截。

## 测试覆盖

26 个用例覆盖合法单段/多段审计、`070702` 校验和篡改、二段静默覆盖
`/init`、目录阴影劫持、硬链接跨区/模式/数据冲突、非零对齐填充与段间垃圾
走私、`../` 穿越、符号链接逃逸与成环、非法设备节点、SUID/SGID 拦截以及
畸形魔数/十六进制字段/截断等攻防场景。
