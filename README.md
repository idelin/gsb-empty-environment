# Mach-O 离线签名完整性审计库

`macho_audit` 是一个零第三方依赖的 C++17 静态库，用于在加载 Mach-O 64 位
可执行文件或动态库前，离线检查 Universal Fat Binary、Load Commands、
`LC_CODE_SIGNATURE`、`CS_SuperBlob` 和 `CS_CodeDirectory` 的结构与页面哈希。

库不执行二进制，也不依赖 Apple Security.framework；SHA-256 与大小端读取均为
仓库内实现。审计对象是调用方读入内存的原始字节。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库目标为 `macho_audit`（别名 `macho_audit::macho_audit`），生成
`libmacho_audit.a`。所有目标使用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

也可关闭测试构建：`-DMACHO_AUDIT_BUILD_TESTS=OFF`。

## 嵌入接口

```cpp
#include <macho_audit/audit.hpp>

#include <cstdint>
#include <vector>

std::vector<std::uint8_t> bytes = /* 读取待加载文件 */;
macho_audit::AuditReport report = macho_audit::audit_bytes(bytes);

if (!report.ok()) {
    for (const macho_audit::Issue& issue : report.issues) {
        // code / offset / architecture / detail 可直接用于日志和阻断决策
    }
}
```

`Issue.offset` 是相对整个输入缓冲区的绝对文件偏移；Fat 输入的架构索引位于
`Issue.architecture`，非架构级错误使用 `kGlobalArchitecture`。`AuditReport`
同时包含每个切片的 CPU、文件区间、`codeLimit`、页大小和槽位数量摘要。

严格策略默认开启，可按部署策略调整：

```cpp
macho_audit::AuditOptions options;
options.require_hard_flag = true;
options.require_kill_flag = true;
options.reject_adhoc = true;
options.reject_get_task_allow = true;
```

## 校验范围

- 识别大端 `FAT_MAGIC` / `FAT_MAGIC_64` 和单个小端 `MH_MAGIC_64`。
- 校验 Fat 表边界、切片 `2^align` 对齐、切片边界、切片互不重叠，以及
  `(cputype, cpusubtype)` 不重复；Fat 声明与内部 Mach 头也要求一致。
- 严格遍历 `ncmds` 条 Load Command，要求每条尺寸合法且总尺寸精确等于
  `sizeofcmds`；所有 `LC_SEGMENT_64` 文件区间必须位于切片内且互不重叠。
- 要求存在唯一的 `__LINKEDIT`，并完整包含唯一的 `LC_CODE_SIGNATURE` 区间。
- 按大端解析 `CS_SuperBlob`，校验 BlobIndex、Blob 边界、Blob 重叠和重复类型。
- 识别 `CSSLOT_CODEDIRECTORY`、`CSSLOT_REQUIREMENTS`、
  `CSSLOT_ENTITLEMENTS`、`CSSLOT_ENTITLEMENTS_DER`；覆盖负索引 `-1..-7`
  的全部特殊槽位。
- 仅接受 SHA-256（`hashType=2`, `hashSize=32`）和 4 KiB–64 KiB 页大小。
- `codeLimit` / `codeLimit64` 必须精确等于 `LC_CODE_SIGNATURE` 的切片内偏移；
  小于该偏移会报告 `code_limit_unsigned_gap`，大于则报告
  `code_limit_mismatch`。
- `nCodeSlots` 必须等于 `ceil(codeLimit / pageSize)`，逐页计算 SHA-256 并
  比对；每个存在的特殊 Blob 按完整原始 Blob 字节计算 SHA-256 并比对。
- 默认拒绝缺失 `CS_HARD` / `CS_KILL`、启用 `CS_ADHOC` 或
  `get-task-allow=true` 的签名。XML Entitlements 和 DER Entitlements 均会检查。

支持 CodeDirectory 版本 `0x20001..0x20600`。该库只验证签名覆盖范围与代码页
完整性，不验证 CMS 证书链、证书有效期或 Apple 信任策略；生产终端代理应将其与
平台签名信任校验组合使用。

## 测试

`tests/test_audit.cpp` 不依赖 `codesign`，会动态生成带真实 SHA-256 页槽和特殊
槽位的合法二进制，并覆盖：

- SHA-256 已知向量。
- 合法单架构、FAT 双架构和 `FAT_MAGIC_64` 双架构。
- Fat 切片区间重叠、重复架构。
- `codeLimit` 与 `codeLimit64` 留白尾部走私。
- `__TEXT` 单字节篡改导致页哈希失配。
- Entitlements 特殊槽位篡改。
- SuperBlob Blob 越界、BlobIndex 越过 SuperBlob 尾部。
- Load Commands 越界、Segment 文件区间重叠。
- `CS_ADHOC`、缺失 `CS_HARD`、XML/DER `get-task-allow` 高危策略。
