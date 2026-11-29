# PE Import & Forwarder Static Audit

可嵌入的 C++17 静态库，用于在加载不可信 Windows PE32/PE32+ 镜像前审计
导入目录、ILT/IAT、导入名称记录、导出转发器与跨模块解析链。实现仅依赖 C++17
标准库。

## 安全不变量

- 仅接受 `MZ`、有效 `e_lfanew`、`PE\0\0` 与 `0x010B`/`0x020B` OptionalHeader。
- 节区虚拟区间和文件区间必须无回绕、无重叠，且不得覆盖 PE 头或节表。
- 所有导入元数据 RVA 必须完整映射到单个节区的文件后备字节；节区空洞、PE 头和文件外指针均拒绝。
- 导入描述符必须由同一 Import Directory 范围内的全零项终止，DLL 名必须无路径穿越、盘符、控制字符且大小写不敏感唯一。
- ILT 与 IAT 必须等长终止、逐项原始值相同，防止保留干净 ILT、篡改 IAT 的双视图欺骗。
- PE32 使用 32 位 Thunk 和 `0x80000000` 序号标志；PE32+ 使用 64 位 Thunk 和
  `0x8000000000000000` 序号标志。序号保留位必须为零，序号范围为 `[1, 0xFFFF]`。
- `IMAGE_IMPORT_BY_NAME` 的 Hint 与名称必须同节、NUL 终止、非空并符合字符策略。
- 各 IAT 文件区间不得互相重叠，也不得与描述符、DLL 名、ILT、导入名称记录重叠。
- 导出表直接解析会校验数组、名称、函数 RVA 和位于 Export Directory 范围内的转发器字符串。
- 转发解析维护 `(dll, symbol/ordinal)` 已访问集合，检测自转发和跨 DLL 环路，并受
  `policy.max_forward_hops` 限制。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库和测试均以 `-Wall -Wextra -Wconversion -Werror`（Clang/GCC）构建。CMake 目标为
`pe_import_audit`，公开头文件位于 `include/pe_import_audit/pe_import_audit.h`。

## API

```cpp
#include "pe_import_audit/pe_import_audit.h"

pe_import_audit::AuditPolicy policy;
policy.max_forward_hops = 16;

auto imports = pe_import_audit::audit_imports(
    pe_import_audit::ByteView{image_data, image_size}, policy);
if (!imports.ok()) {
  // imports.error.code contains the stable rejection reason.
}

auto module = pe_import_audit::parse_export_table(
    pe_import_audit::ByteView{dll_data, dll_size}, policy);
if (module.ok()) {
  std::vector<pe_import_audit::ExportModule> modules{module.module};
  auto chains = pe_import_audit::audit_forwarders(imports, modules, policy);
}
```

`ByteView` 只借用调用方缓冲区，库不持有或修改镜像。`ExportModule` 也可由调用方直接构造，
以便接入已有的导出表视图；随后统一使用 `audit_forwarders` 做解析链审计。

## 测试覆盖

- 合法 PE32/PE32+ 双 DLL 导入表，按名与按序号导入。
- ILT/IAT 条目值或数量不一致、IAT 物理区间重叠。
- 序号为零、序号高保留位非零、跨节尾的 `IMAGE_IMPORT_BY_NAME`。
- `..\evil.dll` 路径穿越及大小写不敏感重复 DLL 名。
- 节区虚拟/物理重叠与指向节区空洞的 RVA。
- 合规单跳转发、自转发、跨双 DLL 环路、悬空目标、越界转发序号、跳数限制、非法导出 RVA 和未终止转发器字符串。
