# OAT Audit

`oat_audit` 是一个可嵌入的 C++17 静态库，用于在 Android ART 加载不可信
`.oat`/`.odex` 前执行纯字节级安全审计。库只依赖 C++ 标准库，自行实现
Adler-32 与 SHA-1，不执行 ELF、DEX 或 OAT 中的任何代码。

## 构建与测试

```sh
cmake -S . -B build \
  -DCMAKE_CXX_COMPILER=/Library/Developer/CommandLineTools/usr/bin/clang++ \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build --output-on-failure
```

库目标使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译；测试目标使用
相同告警策略。可通过 `-DOAT_AUDIT_ENABLE_SANITIZERS=ON` 启用 ASan/UBSan，
通过 `-DOAT_AUDIT_BUILD_TESTS=OFF` 仅构建库。

## 嵌入接口

```cpp
#include "oat_audit/oat_audit.hpp"

std::vector<std::uint8_t> image = LoadUntrustedOat();
oat_audit::AuditPolicy policy;
oat_audit::AuditReport report =
    oat_audit::AuditOat(image.data(), image.size(), policy);

if (!report.ok()) {
  for (const auto& issue : report.issues) {
    // issue.code、issue.file_offset 和 issue.detail 可用于审计日志。
    RejectLoad(oat_audit::ErrorCodeName(issue.code), issue.file_offset,
               issue.detail);
  }
}
```

主要入口：

- `AuditOat(const uint8_t*, size_t, const AuditPolicy&)`：审计内存镜像。
- `AuditOat(const std::vector<uint8_t>&, const AuditPolicy&)`：向量便捷入口。
- `AuditOatFile(path, policy)`：读取文件后调用相同的字节审计路径。
- `Adler32`、`Sha1`：可供调用方独立复核的本地哈希实现。

`AuditIssue.file_offset` 始终是相对输入缓冲区起点的绝对文件偏移。报告同时
给出声明的 DEX 数量、实际遍历的 DEX 数、`OatClass` 数及编译方法数。

## 安全策略

默认 `AuditPolicy` 只接受 `compiler-filter=verify` 与
`compiler-filter=speed`，并要求所有非空 `OatClass` 的状态为
`kVerified`（10）或 `kInitialized`（12）。可通过策略显式放宽允许的过滤器，但
`assume-verified` 不应出现在不受信 AOT 产物策略中。

审计覆盖以下阻断项：

1. **ELF64 容器**
   - 校验 ELF64、小端、节头表与程序头表边界以及所有文件/虚拟区间回绕。
   - 从 `.dynsym` 及其链接的 `.dynstr` 提取唯一、已定义的
     `oatdata`、`oatexec`、`oatlastword`。
   - `oatdata` 必须位于只读、不可写、不可执行节及对应 `PT_LOAD`。
   - `oatexec` 必须位于含 `SHF_EXECINSTR`、不含 `SHF_WRITE` 的节，以及
     不含 `PF_W` 的可执行 `PT_LOAD`；RWX 注入被拒绝。
   - 强制 `oatdata_off < oatexec_off <= oatlastword_off <= file_size`，
     并检查数据/代码定义节没有物理重叠。

2. **OatHeader、键值与 DEX**
   - 校验 `"oat\n"`、`"170"` 至 `"230"` 的三位版本号、合法
     `instruction_set`、`dex_file_count >= 1`、`oat_dex_files_offset`。
   - 强制 `executable_offset == oatexec_off - oatdata_off`。
   - 将头部中的 `adler32_checksum` 置零后，连同完整
     `key_value_store` 重算 Adler-32。
   - `key_value_store` 必须是成对的 NUL 终止 ASCII key/value；拒绝空 key、
     截断项、重复 key 和不在策略白名单内的 `compiler-filter`。
   - 拒绝 `dex_file_location` 中的 `..` 路径分量。
   - 每条嵌入式 DEX 必须完整落入 `[oatdata, oatexec)`，两两区间不得重叠。
   - 校验 DEX 版本 `035` 至 `040`、`file_size`、头部大小、端序标记、DEX
     内部 Adler-32（偏移 12 至 EOF）及 SHA-1（偏移 32 至 EOF）。

3. **OatClass 与方法代码围栏**
   - 每个 `OatDexFile.class_offsets_offset` 指向的数组条目数严格等于对应
     DEX 的 `class_defs_size`，数组范围必须落在 OAT 数据区。
   - 从 DEX `class_def`/`class_data_item` 反解析方法数，用于校验
     `kOatClassSomeCompiled` 位图字节数和越界置位。
   - 校验 `status` 为合法 ART `ClassStatus` 且符合安全策略；非法或未验证
     状态不能伪装为可执行类。
   - `OatClass.type` 仅允许 `0..2`；位图和偏移表必须位于数据段且无整数
     溢出；`OatClass` 记录之间不得物理重叠。
   - 每个已编译方法的 `code_offset` 相对 `oatdata` 解析后必须满足
     `oatexec <= address < oatlastword`，并按目标指令集检查对齐。

## 磁盘布局契约

审计器按 ART 预编译产物的紧凑小端布局读取，不做带填充的结构体
`reinterpret_cast`：

- `OatHeader` 固定为 76 字节。关键偏移：checksum `8`、instruction set `12`、
  DEX 数量 `20`、OAT DEX 文件表 `24`、executable offset `28`、
  key/value store 大小 `72`，键值区紧随其后。
- `OatDexFile` 记录为 24 字节：location size `0`、location offset `4`、
  location checksum `8`、DEX offset `12`、class offsets array offset `16`、
  lookup table offset `20`。location 与 class offsets 均为相对 `oatdata`
  的 32 位偏移。
- `OatClassType` 为 `AllCompiled=0`、`SomeCompiled=1`、`NoneCompiled=2`。
  `OatClass` 起始为 `uint16 status`、`uint16 type`。`SomeCompiled` 随后为
  `uint32 bitmap_bytes`、原始位图字节和已编译方法偏移；`AllCompiled` 随后为
  全部方法偏移；`NoneCompiled` 没有额外字段。方法代码偏移相对 `oatdata`。

## 测试

`tests/oat_fixture.cpp` 从零生成合法 ELF64 双 DEX OAT，包含两个 RX 代码
方法、真实 DEX 头部与哈希、`OatHeader` 校验和、键值区及 `OatClass`。
测试覆盖：

- Adler-32/SHA-1 已知向量与合法双 DEX 全量通过。
- `OatHeader` 单字节篡改触发 Adler-32 失配。
- 嵌入式 DEX 物理区间重叠。
- `key_value_store` 重复 key 与 `compiler-filter=assume-verified` 降级。
- 非法及未验证 `OatClass.status`。
- 编译方法代码指针指向只读数据区。
- `oatexec` 节和 `PT_LOAD` 同时可写形成 RWX。
- DEX Adler-32/SHA-1 篡改、`..` 路径穿越、越界键值区和截断镜像。
