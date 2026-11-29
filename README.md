# pe_audit

`pe_audit` 是一个零第三方依赖的 C++17 静态库，用于在放行 Windows PE32 /
PE32+ 文件前做结构级安全审计。它不执行文件、不加载系统 DLL，也不依赖
Windows SDK 头文件；PE 结构、`WIN_CERTIFICATE`、重定位块和 Delay-Load
描述符均由库内部按字节小端解析。

## 审计能力

- 校验 DOS `MZ`、`e_lfanew`、`PE\0\0`、COFF、PE32/PE32+ Optional Header，
  并限制 `NumberOfRvaAndSizes <= 16`。
- 同时检查节区文件区间与虚拟区间：32 位回绕、越界、覆盖 PE 头、任意两节
  文件区间重叠、任意两节虚拟区间重叠。
- 按 Windows Authenticode 规则计算 SHA-256：排除 `CheckSum` 4 字节、
  `DataDirectory[4]` 8 字节以及证书表原始区间。
- 按文件偏移解析 `WIN_CERTIFICATE` 链，要求 revision `0x0200`、type
  `0x0002`、`dwLength >= 8` 且按 8 字节边界前进。
- 强制证书表起始文件偏移不小于所有节区最大原始结束位置，并拒绝证书表
  与 EOF 之间的任意未认证尾部数据。
- 遍历 `IMAGE_BASE_RELOCATION`，阻断 `SizeOfBlock < 8`、未对齐、越过目录
  边界、未知类型、目标 RVA 回绕、目标落于 PE 头或目标/修补宽度越过映射节区。
- 解析 32 字节 `ImgDelayDescr` 数组（RVA 模式），校验 DLL 名称、hmod、IAT、
  INT 的节区落点；拒绝路径穿越字符、可执行 IAT 和非可写 IAT。

所有解析路径先做边界检查，再访问字节；每个失败面产生独立诊断，便于网关
记录阻断原因。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库和测试目标均启用 `-Wall -Wextra -Wconversion -Werror`（MSVC 下对应
`/W4 /WX`）。

## API

```cpp
#include <pe_audit/pe_audit.hpp>

#include <cstdint>
#include <vector>

std::vector<std::uint8_t> bytes = /* file contents */;

pe_audit::AuditResult report = pe_audit::Audit(bytes);
if (!report.ok()) {
    for (const pe_audit::Diagnostic& diagnostic : report.diagnostics) {
        // diagnostic.code / file_offset / message
    }
}

if (report.authenticode_sha256.has_value()) {
    // report.authenticode_sha256->hex 可与签名中的摘要比对
    bool same = pe_audit::VerifyAuthenticodeSha256(
        report, expected_sha256_bytes);
}
```

`AuditOptions::require_authenticode_certificate` 默认为 `true`，适合作为
终端准入策略。若只做纯结构检查，可设为 `false`，缺失证书表会降级为 warning。

## 测试覆盖

`tests/test_pe_audit.cpp` 在内存中构造合法签名 PE32+，并覆盖：

- SHA-256 标准向量与合法 PE32+ 全量审计；
- Authenticode 摘要的 `CheckSum`、证书表目录项和证书表排除；
- 证书表与节区物理重叠、证书尾部载荷走私、证书链字段畸形；
- `SizeOfBlock == 0`、块越界/未对齐、重定位修正 PE 头和跨节区修补宽度；
- Delay-Load DLL `..`、`/`、`\`、`:` 路径穿越；
- Delay-Load IAT 指向可执行节或只读节；
- 节区物理/虚拟重叠、32 位区间回绕及头部字段畸形。
