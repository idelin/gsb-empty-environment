# aper-stream

可嵌入的 C++17 流式 ITU-T X.691 ALIGNED PER（BASIC-PER 对齐变体）解析库。
输入可以按任意字节边界切分；事件序列、数值和绝对位偏移与整段一次性读取保持一致。

## 能力范围

- 受限整数、半受限整数、无界整数，含扩展根/扩展值。
- `BOOLEAN`、`NULL`、`ENUMERATED`、`CHOICE`、`SEQUENCE`、`SEQUENCE OF`。
- 定长与变长 `BIT STRING` / `OCTET STRING`，以及 `SIZE`/`COUNT` 约束。
- X.691 无约束长度决定因子：`0..127`、`128..16383`、16K/32K/48K/64K
  片段计数，以及片段剩余长度和终止长度 0。
- 根可选项存在位图、扩展位、扩展附加项数量、扩展附加位图。
- 开放类型封装：长度前缀 + 八位组对齐内容；已知扩展递归解码，未知扩展按开放类型长度精确跳过。
- 严格零填充检查、最大嵌套深度、单值/单消息字节上限、扩展位图上限。

公共头文件：

- `include/aper/aper.hpp`：模式类型、值、事件、错误和流式 `Decoder`。
- `include/aper/encoder.hpp`：参考编码器，供测试、灰盒差分和互操作验证使用。

## 快速使用

```cpp
#include "aper/aper.hpp"

using namespace aper;

auto frame = types::sequence(
    {
        types::field("sequence", types::integer(0, 65535)),
        types::field("payload", types::octet_string(0, 65536)),
        types::field("tail", types::fixed_bit_string(16)),
        types::field("mode", types::enumerated({"idle", "run", "alarm"})),
    },
    {
        types::extension_field("ext_value", types::integer(0, 65535)),
        types::extension_field("ext_blob", types::octet_string(0, 64), true),
    },
    true);

Decoder decoder(frame, [](const Event& event) {
    // event.encoded_bits: 完整字段编码区间 [start, end)
    // event.value_bits:   语义值区间，例如 BIT/OCTET STRING 内容
    if (event.kind == EventKind::FieldValue) {
        // 按 event.path / event.name 分发
    }
});

for (auto chunk : transport_chunks) {
    FeedResult result = decoder.feed(chunk.data(), chunk.size());
    if (result.status == Status::Error) break;
}

Status final = decoder.finish();
```

每个完整消息结束时会发出 `MessageEnd`，其 `event.value` 是完整根结构；
`decoder.last_message()` 指向最近一个完整消息。可选字段在结构体中保留
`Field::present = false`，但不会产生字段值事件。

## 事件模型

事件顺序固定，不依赖传输切分：

- `MessageBegin` / `MessageEnd`
- `ContainerBegin` / `ContainerEnd`（`SEQUENCE`、`CHOICE`、`SEQUENCE OF`）
- `FieldValue`（标量字段）
- `PresenceBitmap` / `ExtensionBitmap`
- `ExtensionBegin` / `UnknownExtension` / `ExtensionEnd`

`Event::encoded_bits` 包含该字段自己的扩展位、长度决定因子、对齐填充；
`Event::value_bits` 指向实际语义数据。所有位编号从调用方交给解码器的第一个
字节最高位开始，使用半开区间 `[start, end)`。

## 错误与安全中止

`DecodeError::bit_offset` 给出首个违规位的绝对零基位号，同时提供：

```cpp
error.byte_offset;  // bit_offset / 8
error.bit_in_byte;  // 字节内 MSB 优先编号，0..7
error.code;         // 错误类别
error.path;         // 出错字段路径
```

错误类别包括：

- `InvalidLengthDeterminant`：非法 `0xC0` / `0xC5..0xFF` 长度形式。
- `LengthOutOfRange`：超出约束或配置上限。
- `ValueOutOfRange`：受限整数/枚举/选择索引越界。
- `TruncatedPresenceBitmap` / `TruncatedExtensionBitmap`。
- `MaxNestingDepthExceeded`：复合类型或开放类型嵌套过深。
- `NonCanonicalPadding`：对齐填充或 BIT STRING 尾部填充非零。
- `InvalidOpenType` / `OpenTypeContentMismatch`：开放类型长度或内容不一致。
- `TrailingData`：单消息解码后仍有不合法残余。
- `MessageTooLarge` / `ResourceLimit`。

进入错误状态后，后续 `feed()` 不再解析，也不会发生越界访问。

## 内存与吞吐

解码器不缓存历史输入。输入按 `feed_quantum` 切片追加到小型前视缓冲区，
已消费前缀立即回收；每个消息结束时释放上一消息。默认上限：

```cpp
DecoderOptions options;
options.max_value_bytes = 16ull * 1024 * 1024;
options.max_message_bytes = 32ull * 1024 * 1024;
options.max_depth = 64;
options.max_extension_bitmap_bits = 1ull << 16;
```

可用 `DecoderOptions` 按部署环境调小。`UnknownExtension` 只保留该扩展的
开放类型原始内容，不会把后续信令字节并入当前扩展。

本仓库附带基准程序：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/aper_bench 1073741824
```

在本机 Apple Silicon、Release 构建、单核、64 KiB 消息流上实测：

- 1 GiB 连续流约 3.2 GiB/s（远高于 240 MiB/s 目标）；
- 常驻峰值约 2.2 MiB（不含调用方输入缓冲）；
- 16 KiB/32 KiB/48 KiB/64 KiB 片段、逐字节切分、随机切分与整段读取事件完全一致。

## 模式构建 API

```cpp
types::integer(lb, ub, extensible);
types::semi_constrained_integer(lb, extensible);
types::unconstrained_integer(extensible);
types::enumerated({"a", "b"}, extensible, {"c"});
types::bit_string(lb, ub, extensible);
types::fixed_bit_string(n, extensible);
types::octet_string(lb, ub, extensible);
types::fixed_octet_string(n, extensible);
types::sequence(root_components, extension_additions, extensible);
types::choice(root_alternatives, extension_alternatives, extensible);
types::sequence_of(element_type, lb, ub, extensible);
types::open_type();
```

组件通过 `types::field(name, type, optional)`、
`types::extension_field(name, type, optional)` 和
`types::alternative(name, type)` 构造。

## 兼容性说明

- 扩展附加项按 X.691“数量 + 位图 + 开放类型”形式解析，因此新版本发送方
  多出的扩展位不会破坏旧版本接收方。
- 显式扩展附加组 `[[ ... ]]` 的组内位图语义未建模；请将组内元素展开为
  独立扩展附加项，或使用 `OpenType` 保留原始内容。
- 编码器是参考实现，整数限制为 64 位；解析器同样以 64 位整数为公开值类型。

