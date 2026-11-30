# btf_core

零外部依赖、header-only 的 C++17 BTF 解析器与 eBPF CO-RE
(Compile Once - Run Everywhere) 重定位库。它面向无内核头文件环境下的
可观测性探针/加载器：直接解析内存中的 `.BTF` 原始二进制节区，在编译期
Local BTF 与运行期 Target BTF 之间匹配结构体字段路径，计算重定位值并原地
改写 64 位 eBPF 指令。

## 文件

- `include/btf_core.hpp`：完整实现，单头文件，无外部依赖。
- `tests/btf_builder.hpp`：测试用真实二进制 BTF 构造器（小端/大端）。
- `tests/test_btf_core.cpp`：单元测试。
- `CMakeLists.txt`：导出 `btf_core::btf_core` INTERFACE 库目标。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

测试目标以
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译，零告警。

## 快速使用

```cpp
#include "btf_core.hpp"

std::vector<uint8_t> local_btf = /* ELF .BTF 节区 */;
std::vector<uint8_t> target_btf = /* /sys/kernel/btf/vmlinux 或目标内核 BTF */;

btfcore::Btf local(local_btf.data(), local_btf.size());
btfcore::Btf target(target_btf.data(), target_btf.size());
if (!local.valid() || !target.valid()) {
  // local.error() / target.error()
}

btfcore::CoreReloResult relo;
if (!btfcore::compute_relocation(
        local, target, root_type_id, "0:2:1:0",
        btfcore::CoreReloKind::FieldByteOffset, relo)) {
  // relo.error
}

std::vector<uint64_t> insns = /* 每条 eBPF 指令占一个 64 位字 */;
btfcore::PatchStatus status;
if (!btfcore::patch_bpf_instruction(insns.data(), insns.size(), insn_index,
                                    relo, status)) {
  // status == OffsetOutOfRange 等
}
```

更便捷的入口是 `relocate_bpf_instruction()`，它组合了计算与补丁两个步骤。

## 功能说明

### BTF 二进制解析

- 校验 magic `0xEB9F`，通过 magic 原始字节自动识别小端/大端。
- 校验 `version`、`hdr_len`、`type_off/type_len`、`str_off/str_len`，
  所有类型记录、成员名、枚举名均做节区边界检查，不越界读取。
- 解码 `INT`、`PTR`、`ARRAY`、`STRUCT`、`UNION`、`ENUM`、`ENUM64`、
  `FWD`、`TYPEDEF`、`VOLATILE`、`CONST`、`RESTRICT`，并兼容
  `FUNC`、`FUNC_PROTO`、`VAR`、`DATASEC`、`FLOAT`、`DECL_TAG`、
  `TYPE_TAG`。
- `kflag=1` 时按 BTF 规范解码成员 `offset`：高 8 位为位域宽度，低 24 位为
  位偏移；普通成员按字节偏移解码。
- 解析器持有调用方缓冲区指针，调用方需保证缓冲区生命周期覆盖 `Btf` 对象。

### CO-RE 访问规范与匹配

- 访问字符串为冒号分隔的 GEP 索引链，例如 `"0:2:1:0"`；第一个分量是根
  对象索引（通常为 0，非 0 时按根类型大小做数组步进），其后是成员/数组
  索引。例如 `&s->a` 为 `"0:0"`，`&s->b[5]` 为 `"0:1:0:5"`，`s[2]->pid`
  为 `"2:0"`。根类型 id 由 `root_type_id` 参数单独给出（与内核 `.BTF.ext`
  的 `type_id + access_str` 约定一致）。
- Local 侧解析索引链时自动穿透 `TYPEDEF`/`CONST`/`VOLATILE`/`RESTRICT`/
  `TYPE_TAG`，并透明穿过匿名 `STRUCT`/`UNION`；若访问链省略匿名层级
  （只有单个匿名容器），解析器会安全下钻重试。
- Target 侧按字段名递归查找，支持字段重排、字段插入以及新增匿名
  struct/union 嵌套；对匿名层级做深度限制，避免异常类型图。
- 类型匹配检查 struct/union 类别、标量宽度、数组元素类型、枚举宽度；
  同宽度 int 的符号性差异允许匹配（由 `FieldSigned` 报告目标符号性），
  不同内核的结构体字段布局差异不视为不兼容。指针类型按宽松规则匹配，
  避免 pointee 变化导致误拒绝。
- 类型名和字段名均支持 `foo___flavor` 后缀裁剪；精确名称优先于 flavor
  匹配。
- 多个同名字段/同构根类型同时匹配时返回歧义错误，不做任意选择。

### 重定位

支持的 `btfcore::CoreReloKind`：

| 枚举 | 数值 | 语义 |
| --- | ---: | --- |
| `FieldByteOffset` | 0 | Target 字段字节偏移 |
| `FieldByteSize` | 1 | Target 字段字节大小（位域为 bit_size/8） |
| `FieldExists` | 2 | 字段存在为 1，缺失为 0 |
| `FieldSigned` | 3 | 字段有符号为 1；枚举按有符号处理 |
| `FieldLshiftU64` | 4 | `64 - bit_offset%8 - bit_size` |
| `FieldRshiftU64` | 5 | `64 - bit_size` |
| `EnumvalValue` | 11 | 按枚举值名匹配并返回 Target 枚举值 |

`FieldExists` 在 Target 类型缺失、字段缺失或字段类型不兼容时成功返回 0，
不会让加载失败；但歧义匹配仍作为错误拒绝。其余重定位在字段缺失/不兼容时
返回失败。

### eBPF 指令补丁

- `BPF_CORE_FIELD_BYTE_OFFSET` 可写入 `LDX`/`STX`/`ST` 的 16 位 `off`，
  超过 `INT16_MAX` 返回 `OffsetOutOfRange`；也可写入 `ALU` 的 32 位立即数
  或 `LD_IMM64` 的 64 位立即数。
- `FieldByteSize`/`FieldExists`/`FieldSigned`/`FieldLshiftU64`/
  `FieldRshiftU64`/`EnumvalValue` 支持 `ALU`/`ALU64` 的 32 位立即数和
  `LD_IMM64` 的 64 位立即数。
- `LD_IMM64` 使用两个指令槽：低 32 位写入第一槽 `imm`，高 32 位写入第二槽
  `imm`；第二槽必须存在且 `code == 0`，否则返回 `MissingSecondSlot` /
  `BadSecondSlot`。
- 指令按 8 字节 `BpfInsn` 布局原位改写；补丁写入的是绝对 Target 值。

## 限制

- BTF 不记录指针宽度，`PTR` 大小按 eBPF 目标平台假定为 8 字节。
- `LD_IMM64` 第二槽需为 clang 生成的零 `code` 占位槽。
- 访问字符串不内嵌根类型 id；根类型 id 单独传入。
- 库不负责从 ELF 中定位 `.BTF`/`.BTF.ext` 节区，也不解析 `.BTF.ext`
  重定位记录；这些由调用方加载器完成。

## 测试覆盖

测试用构造器生成真实 BTF 头、type 节区和 str 节区，覆盖：

- 小端/大端解析，全部要求的 `BTF_KIND_*` 解码，kflag 位域编码。
- 非法 magic、截断节区、越界 name_off、非法 kind、异常 hdr_len。
- 字段重排、匿名 union 穿透（含省略匿名层级的访问链）、typedef/const
  路径穿透。
- 位域 LSHIFT/RSHIFT、`BYTE_SIZE`、`SIGNED`。
- `___flavor` 类型名/字段名匹配及精确名优先。
- 字段缺失/类型不兼容的 `FIELD_EXISTS` 置 0，歧义匹配拒绝。
- 数组索引、`ENUM`/`ENUM64` 值重定位（含负值与 64 位值）。
- `LDX`/`STX`/`ALU` 补丁、`LD_IMM64` 双槽补丁、16 位偏移溢出错误。
