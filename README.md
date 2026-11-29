eBPF 程序安全准入平台与内核加载前置校验器在将不可信的 `.BTF`（BPF Type Format）二进制段提交至内核 `bpf(BPF_BTF_LOAD)` 前，需要对其头部布局、类型表顺序解码、类型依赖图环路以及结构体位域/数组/数据段尺寸边界执行静态安全审计，阻断攻击者构造 `TYPEDEF`/`STRUCT`/`ARRAY` 值引用环路诱发验证器无限递归、利用 `INT` 或 `STRUCT` 位域偏移叠加触发整数溢出越界读、伪造 `name_off` 越出字符串表或破坏 NUL 终止，以及在 `DATASEC` 中构造重叠变量偏移实施内存视图混淆。请在当前仓库中实现一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

1. **`btf_header` 边界与字符串表/类型表顺序解码核验**：解析 24 字节小端 `btf_header`，校验魔数 `0xEB9F`、`version == 1`、`flags == 0`、`hdr_len >= 24`、`type_off`/`str_off` 4 字节对齐且 `hdr_len + type_off + type_len <= image_size`、`hdr_len + str_off + str_len <= image_size`（无 64 位回绕且类型区与字符串区互不重叠）；强制字符串表首字节与末字节均为 `\0`；顺序解码全部 `btf_type`（12 字节头：`name_off`、`info`、`size`/`type`）并编号为 `1..N`，支持全部标准类型（`INT 1`、`PTR 2`、`ARRAY 3`、`STRUCT 4`、`UNION 5`、`ENUM 6`、`FWD 7`、`TYPEDEF 8`、`VOLATILE 9`、`CONST 10`、`RESTRICT 11`、`FUNC 12`、`FUNC_PROTO 13`、`VAR 14`、`DATASEC 15`、`FLOAT 16`、`DECL_TAG 17`、`TYPE_TAG 18`、`ENUM64 19`），核验 `info` 保留位全零、各类型变长尾载荷总字节精确消费至 `type_len` 末尾，以及所有类型名与成员名 `name_off < str_len`。
2. **类型引用越界与值依赖有向图环路阻断**：核验所有 `PTR`、`ARRAY`（`type`/`index_type`）、`STRUCT`/`UNION` 成员、`TYPEDEF`/`CONST`/`VOLATILE`/`RESTRICT`/`TYPE_TAG`/`DECL_TAG`、`FUNC`/`FUNC_PROTO` 与 `VAR`/`DATASEC` 引用的 `type_id` 严格落于 `[0, N]`（并按各类型规范拒绝非法的 `0` 即 `void` 引用，如 `STRUCT` 成员或 `ARRAY` 元素为 `void`）；构建不含 `PTR` 间接边的类型值依赖有向图，使用三色 DFS 彻底阻断 `TYPEDEF -> TYPEDEF` 自环/互环、`STRUCT` 直接值包含自身或经由 `ARRAY`/`UNION` 间接形成的值包含环路。
3. **`INT` 位域、`STRUCT`/`UNION` 成员布局、`ARRAY` 尺寸与 `DATASEC` 重叠审计**：对 `BTF_KIND_INT` 校验 `nr_bits` 落于 `1..128` 且 `bits_offset + nr_bits <= size * 8`；递归计算每个非指针类型的精确字节/比特尺寸，拦截 `BTF_KIND_ARRAY` 的 `nelems * elem_size` 溢出；对 `BTF_KIND_STRUCT`/`BTF_KIND_UNION` 依据 `kflag`（`info >> 31`）正确解码每个成员的 `bit_offset` 与 `bitfield_size`（`kflag == 1` 时低 24 位为位偏移、高 8 位为位域宽），强制校验 `bit_offset + effective_member_bits <= struct_size * 8`（无溢出，拦截位域或嵌套成员越出结构体尾），并对 `STRUCT` 校验成员位偏移单调不减且不重叠；对 `BTF_KIND_DATASEC` 校验所有 `btf_var_secinfo` 的 `[offset, offset + size)` 严格落于 `datasec.size` 内且两两互不重叠。

交付头文件、源码、构建配置与单元测试，覆盖合法复杂 BTF（含嵌套结构体位域、数组、函数原型、指针自引用结构体与 `DATASEC`）全量通过、字符串表缺失尾 NUL 与 `name_off` 越界、`TYPEDEF`/`STRUCT` 值引用环路（同时确认经 `PTR` 自引用合法放行）、`INT` 与 `STRUCT` `kflag == 1` 位域溢出结构体尾、`ARRAY` 乘法溢出，以及 `DATASEC` 变量区间重叠等攻防场景。

## 实现与使用

公共接口位于 `include/btf_audit.h`，实现位于 `src/btf_audit.cpp`。调用方只需提供不可信 BTF 镜像的只读字节区间：

```cpp
#include "btf_audit.h"

btf_audit::AuditResult result =
    btf_audit::audit(image.data(), image.size());
if (!result.ok()) {
    // result.status、result.error_offset、result.message 可直接用于拒绝加载
}
```

审计按以下顺序执行，任一阶段失败即返回，不会进入内核加载路径：

1. 24 字节小端头、分段边界/对齐/互不重叠、字符串表 NUL 终止。
2. 全部类型顺序解码、精确载荷消费、`info` 保留位、名称偏移和类型引用范围。
3. 排除 `PTR` 边的三色 DFS 值依赖环检测。
4. 非递归拓扑尺寸计算，拦截数组乘法溢出及未知尺寸值成员。
5. `INT` 位域、`STRUCT`/`UNION` 布局和 `DATASEC` 区间重叠检查。

BTF 不编码指针宽度；本审计器面向 eBPF/LP64 目标，将 `PTR` 固定为 64 位参与结构体成员边界计算。

构建与测试：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试集覆盖 19 种标准 kind 的合法复杂镜像，以及头/字符串、值环、指针自引用、整数与结构位域越界、数组乘法溢出和 `DATASEC` 重叠/越界场景。
