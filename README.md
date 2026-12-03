# fb_verify

`fb_verify` 是一个无第三方依赖的 C++17 FlatBuffers 静态校验库，用于零拷贝 RPC
网关在解引用内存映射缓冲前完成 Schema 驱动的结构与边界检查。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

目标 `fb_verify` 为静态库，公共头文件位于 `include/fb_verify/fb_verify.hpp`
（也可包含 `include/fb_verify.h`）。测试不依赖 GoogleTest 或 FlatBuffers SDK。

## 公共 API

- `FbSchema`：表定义、Struct 定义、根表索引以及可选的四字节 File Identifier。
- `FbVerifyPolicy`：节点访问数、已验证字节数和递归深度上限；值为 `0` 表示禁用该项预算。
- `FbFinding`：错误码、绝对缓冲偏移和可读诊断信息。
- `FbVerificationResult`：`findings`、统计信息以及 `ok()` / `operator bool`。
- `verify_flatbuffer(data, size, schema, policy)`：同步、只读、失败即停止的验证入口。

```cpp
#include "fb_verify/fb_verify.hpp"

fb_verify::FbSchema schema;
schema.name = "Envelope";
schema.has_file_identifier = true;
schema.file_identifier = {{'G', 'W', 'A', 'Y'}};
schema.root_table = 0;
schema.tables.resize(2);
schema.structs.push_back({"Point", 8, 4});

schema.tables[0].fields = {
    {"id", 0, fb_verify::make_scalar(fb_verify::FbScalarType::UInt32)},
    {"name", 1, fb_verify::make_string()},
    {"child", 2, fb_verify::make_table(1)},
    {"points", 3, fb_verify::make_vector_of_struct(0)},
};

auto result = fb_verify::verify_flatbuffer(mapped_data, mapped_size, schema);
if (!result) {
    const fb_verify::FbFinding& finding = result.findings.front();
    // finding.code, finding.offset, finding.message
}
```

Union 由 `FbTable::unions` 描述，`type_slot` 对应 `uint8` 判别字段，`value_slot`
对应 Table 偏移字段。`variants` 将非零 tag 映射到 Schema 内的表索引。Vector 元素可为
标量、定长 Struct、String 或 Table；字符串/表元素按四字节相对偏移校验。

字段使用 C++17 聚合初始化时，可按 `FbField{name, slot, type}` 的成员顺序书写；
`make_*` 辅助函数用于构造常用 `FbType`。

## 校验不变量

1. 所有多字节头部均按小端读取；根偏移要求四字节对齐并位于 `[4, size - 4]`。
2. `vtable_pos = table_pos - soffset_t` 使用有符号安全计算，拒绝负位置、奇数对齐、
   头部越界、`vtable_size < 4` 或奇数、`table_inline_size < 4` 以及对象越界。
3. 非零字段偏移必须满足 `>= 4`、`field_off + field_size <= table_inline_size`，
   且字段绝对地址满足自然对齐。
4. String 的长度、数据与末尾 `\0` 全部位于缓冲内。
5. Vector 的 `count * element_size` 使用 64 位检查，载荷不得越过缓冲尾部。
6. Table 递归使用活动祖先栈阻断回指；所有节点与已读字节计入预算，拦截钻石 DAG
   指数放大、超深递归与超量遍历。
7. Union 的 type 与 value 字段必须同步：`NONE` 不允许值字段，非 `NONE` 必须有值字段
   且 tag 必须存在于 Schema。

校验器假定 Schema 本身由可信调用方提供，但仍会拒绝越界索引、无效 Struct 布局、
重复 Union tag 等无效描述，返回 `InvalidSchema`。

## 对抗测试

`tests/fb_verify_tests.cpp` 直接构造 FlatBuffers 字节布局，覆盖：

- 带 File Identifier 的合法嵌套 Table/String/Vector/Struct 缓冲与合法 Union；
- `soffset_t` 导致的 `vtable` 负位置下溢；
- 奇 `vtable_size` 和非法 `table_inline_size`；
- 试图用 32 位回绕构造的 Table 互指环（64 位安全算术拒绝）；
- 共享子节点形成指数级访问的钻石 DAG；
- `Vector` 长度 `0x40000001` 的乘法/尾部越界攻击；
- 缺少 `\0` 终止符的 String；
- Union type/value 错配；
- 非法 File Identifier、根偏移对齐、字段自然对齐及字节预算。
