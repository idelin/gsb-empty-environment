# amf3-stream — 纯标准库 C++20 流式 AMF3 解码引擎

面向实时交互媒体信令审计与消息归档场景的 AMF3（Action Message Format 3）
**流式解码库**。仅使用 C++20 标准库（`<span>`、`<variant>`、`<shared_ptr>`、
`<bit_cast>` 等），CMake 构建，**零外部依赖**。支持任意分片输入、跨分片
29 位变长整数、三套按顶层消息隔离的动态引用表、精确到字节的错误偏移与
边界恢复、128 层嵌套上限、严格 UTF-8 校验，以及大字节数组的零拷贝流式
透传。

## 能力清单

| AMF3 标记 | 类型 | 解码要点 |
| --- | --- | --- |
| `0x00/0x01` | Undefined / Null | 单字节 |
| `0x02/0x03` | Boolean false / true | 单字节 |
| `0x04` | Integer | U29 线编码，按 **29 位二进制补码**符号扩展，范围 `[-2^28, 2^28-1]`（即 `[-268435456, 268435455]`）；同时保留原始 `u29` |
| `0x05` | Double | 大端 IEEE-754 binary64，按位保留 NaN/±0/∞ |
| `0x06` | String | U29 头（低位引用标志）+ 严格 UTF-8；非空串入字符串表 |
| `0x07/0x0B` | XMLDocument / XML | 对象表帧编码的 UTF-8 文本 |
| `0x08` | Date | U29 对象引用/内联头 + 大端 double（Unix 毫秒） |
| `0x09` | Array | 稀疏关联段（字符串键值对，空串键终止）+ `dense_count` 个稠密值；支持字符串/对象引用 |
| `0x0A` | Object | 完整 traits 位布局：对象引用 / traits 引用 / 内联 traits；`bit2=externalizable`、`bit3=dynamic`、`info>>4=密封成员数`；区分密封属性与动态属性 |
| `0x0C` | ByteArray | U29 长度头 + 原始字节；事件 API 按块零拷贝透传，不整包驻留 |
| `0x0D/0x0E/0x0F` | Vector&lt;int/uint/double&gt; | 计数头 + fixed 标志 + 大端 S32/U32/F64 元素，紧凑存储 |
| `0x10` | Vector&lt;Object&gt; | 额外元素类名字符串 + 完整 AMF3 值序列 |
| `0x11` | Dictionary | 计数头 + `weakKeys` U8 + 计数对任意类型键值 |

每个顶层消息独立维护三套引用表（与 `flash_lso`/Adobe 规范一致）：

- **字符串表 `StringTable`**：字符串值、数组/对象键、类名、密封成员名、Vector&lt;Object&gt; 类型名；
- **对象表 `ObjectTable`**：所有复杂值（Object/Array/Date/XML/ByteArray/Vector/Dictionary）共享同一索引空间；
- **特征描述表 `TraitTable`**：类名 + 密封成员名列表 + dynamic/externalizable 标志，支持 traits 引用。

消息之间表完全重置，因此跨消息引用会被精确判为越界；同一消息内的引用保持
对象同一性（DOM 用共享节点表示），并可处理合法的循环引用。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

产物：

- `build/libamf3.a`：静态库（头文件即实现，另含 C ABI 编译单元）；
- `build/libamf3.dylib`（Linux 为 `libamf3.so`）：稳定 **C ABI** 共享库；
- `build/amf3dump`：命令行审计工具；
- `build/amf3_tests`：22 个内置测试用例（自研迷你框架，无第三方依赖）；
- `build/amf3_bench`：吞吐/常驻内存基准。

CTest 包含：`amf3_core`（全部 C++ 用例）、`amf3_c_abi`（纯 C 消费者链接
共享库）、`amf3_cli_smoke`（CLI 内置向量与逐切分等价自检）、
`amf3_throughput_gate`（`>=320 MB/s` 且峰值 RSS `<=16 MiB` 门禁）。

> 工具链说明：工程仅依赖系统 C++20 编译器与 CMake（≥3.20）。在部分
> 预置 macOS 环境中 `/usr/bin/ar` 是失效的 xcode-select 垫片，
> `CMakeLists.txt` 会自动回退到 `/Library/Developer/CommandLineTools/usr/bin/ar`。

## 快速使用

### 1. 整段解码为 DOM

```cpp
#include "amf3/amf3.hpp"

std::vector<std::uint8_t> bytes = /* 连续拼接的 AMF3 消息 */;
amf3::DecodeResult result = amf3::decode_buffer(bytes);
if (!result.ok()) {
    // result.error / result.diagnostics 携带精确偏移
    std::fprintf(stderr, "%s\n", result.error->format().c_str());
}
for (const amf3::Message& message : result.messages) {
    const amf3::Value& root = message.root;
    if (root.is(amf3::ValueType::Object)) {
        const amf3::ObjectData& object = root.as_object();
        // object.class_name / sealed_names / sealed_values /
        // dynamic_properties / externalizable ...
    }
}
```

`DecodeResult` 同时给出每条消息的 `start_offset/end_offset`。空输入返回
`ErrorCode::EmptyStream`（偏移 0）；`06 01` 是合法的**空串消息**；
中途字节耗尽返回 `TruncatedMessage`（偏移为 EOF 位置），三者严格区分。

### 2. 任意分片等价

```cpp
std::vector<std::vector<std::uint8_t>> chunks = /* 任意切分，含 1 字节片 */;
amf3::DecodeResult a = amf3::decode_buffer(whole);
amf3::DecodeResult b = amf3::decode_chunks(chunks);
// render_json(a) == render_json(b)，偏移完全一致
```

底层 `Cursor` 以零拷贝 span 读取当前分片，仅对 U29/定长头做跨片拼接；
负载通过 `read_payload` 逐 span 透传。测试对同一丰富夹具枚举了 1..64
字节分片与 64 组确定性随机切分，并比较 JSON 与事件轨迹。

### 3. 流式事件消费（有界内存 / 大字节数组）

```cpp
class MyVisitor : public amf3::Visitor {
    void byte_array_begin(std::uint64_t len, std::uint32_t idx,
                          amf3::EventMeta meta) override { /* 准备落盘 */ }
    void byte_array_chunk(std::span<const std::uint8_t> chunk) override {
        out_.write(reinterpret_cast<const char*>(chunk.data()), chunk.size());
    }
    void byte_array_end() override { /* 归档完成 */ }
    // 其余事件按需覆盖：object_begin/array_begin/vector_begin/...
};

amf3::FileChunkSource?  // 库提供 IChunkSource / SpanSource / ChunkSpanSource /
                        // ChunkVectorSource；可自行实现文件/管道源
MyVisitor visitor;
amf3::StreamOutcome out = amf3::decode_source(source, visitor, amf3::Options{});
```

事件接口覆盖全部类型与引用事件；`string_view/span` 仅在回调期间有效，
需要保留请自行拷贝。参考实现见 `include/amf3/audit.hpp` 的
`TraceVisitor`（确定性缩进审计轨迹，偏移可直接用于分片 diff）与
`StatsVisitor`（计数 + FNV-1a 64 负载指纹）。

### 4. 错误恢复

```cpp
// 严格：首个错误即停，已解出的前序消息保留在 result.messages
auto strict = amf3::decode_buffer(data);

// 韧性：报告每个 Diagnostic，并从前向扫描到的首个“可完整探测且其后为
// EOF/合法标记”的边界继续解码
auto resilient = amf3::decode_buffer_resilient(data);
for (const auto& d : resilient.diagnostics) std::cout << d.format() << '\n';
for (const auto& r : resilient.recoveries)
    std::cout << "recover " << r.error.offset << " -> " << r.resume_offset << '\n';
```

可恢复的错误包括非法标记、引用越界（字符串/对象/traits 三表）、
嵌套超过 128 层、非法 UTF-8、未声明外化对象。`decode_chunks_resilient`
提供分片版本，恢复偏移与整段一致。找不到合法边界时返回
`NoRecoveryBoundary` 语义（`result.error` 置位）。

### 5. 外化对象策略

AMF3 对象 traits 的 `externalizable=1` 表示类自行序列化（如
`Externalizable.readExternal`），线格式没有通用长度边界。库默认**显式拦截**：
抛出/返回 `ExternalizableUndeclared`（偏移为对象标记，附带类名与 trait 索引），
绝不按普通属性错位解析。可为已声明类注册处理器消费自定义负载：

```cpp
struct MyExtHandler : amf3::ExternalizableHandler {
    void read_external(amf3::Cursor& cur, std::string_view class_name) override {
        std::uint8_t header[4];
        cur.read_exact(header);  // 必须精确消费该类的自定义字节
        /* ... */
    }
};
amf3::Options options;
options.externalizable["com.example.Secret"] = std::make_shared<MyExtHandler>();
```

### 6. C ABI（供 Python ctypes / Go cgo / Node FFI 等）

```c
#include "amf3/c_api.h"
char *json = NULL, *err = NULL;
int rc = amf3_decode_json(data, len, AMF3_FLAG_RECOVER, &json, &err);
/* rc: 0 全净；1 有诊断（JSON 仍含已恢复消息）；2 参数错；3 OOM；4/5 异常 */
/* JSON 文档见 include/amf3/json.hpp 的 render_json 结构 */
amf3_free_string(json);
amf3_free_string(err);
```

### 7. 命令行

```bash
amf3dump capture.amf3                 # 缩进事件轨迹（流式，默认 64KiB 读块）
amf3dump --chunk 1 capture.amf3        # 强制 1 字节分片，输出应与整段逐字节相同
amf3dump --stats capture.amf3          # 类型计数与负载 FNV 指纹
amf3dump --json capture.amf3           # 完整 DOM JSON（含引用 id / $ref）
amf3dump --recover --json bad.amf3     # 错误恢复 + JSON 诊断
amf3dump --selftest-vectors            # 内置向量与全切分自检
cat capture.amf3 | amf3dump -          # 标准输入
```

退出码：`0` 全部消息干净解码；`1` 存在诊断（含空流/截断/非法标记等）；
`2` 用法错误。诊断同时写入 stderr，结构化结果写入 stdout。

## 错误模型与偏移约定

`amf3::Diagnostic` 字段：`code`、`offset`（0 基绝对偏移，主定位）、
`detail_offset`（如非法 UTF-8 字节）、`table`（String/Object/Traits）、
`index`（越界引用索引）、`marker`（观察到的标记字节）、`class_name`、
`message`。

| 场景 | `offset` 指向 |
| --- | --- |
| 非法标记 | 标记字节本身 |
| 引用越界 | 该引用 U29 头的首字节 |
| 非法 UTF-8 | 首个非法/截断/代理/超范围字节的绝对偏移 |
| 嵌套超 128 层 | 触发上限的容器标记字节 |
| 未声明外化对象 | 对象标记 `0x0A` |
| 截断 | 流末尾（缺失字节的预期位置） |

内部用 `ParseError` 沿单条消息栈展开，在消息/会话边界捕获；一次性 API
不向调用方抛出解析异常（C ABI 另有异常兜底）。

## 性能与内存（本机实测）

工具链：Apple Clang 21（`-std=c++20 -O3`，Release），Apple Silicon，
单线程。`amf3_bench` 以 1217 字节的丰富消息模式（含 1 KiB 字节数组、
double 向量、稀疏数组、字典、动态对象）在生成器中分块重复喂入，
不物化整个输入：

```
amf3_bench 268435456 65536
  actual=268435380 bytes (220029 messages), block=65536 pattern=1220
  time=0.564 s  throughput=453.8 MiB/s (475.9 MB/s)
  max_rss=1998848 bytes (1.91 MiB)
  gate(>=320 MB/s, rss<=16MiB): PASS
```

分片粒度敏感性（同一基准）：4 KiB 块约 411 MB/s，256 B 块约 336 MB/s；
1 字节病态分片仍保证与整段等价（吞吐受逐字节源调度影响，不作为性能门禁）。
内存约束来自：解析器只持有当前分片 span 与小块拼接状态；三套表按顶层消息
创建并在消息结束后销毁；大字节数组经 `read_payload` 零拷贝分块透传。

## 目录结构

```
include/amf3/
  error.hpp     标记/错误码/Diagnostic/Options/ParseError
  utf8.hpp      严格 UTF-8 校验（含增量校验器）与 i29 符号扩展
  cursor.hpp    IChunkSource、多种源、跨分片 Cursor、ExternalizableHandler
  tables.hpp    String/Object/Traits 三表与 MessageState
  visitor.hpp   流式事件接口与事件信息结构
  value.hpp     DOM 值模型（共享节点，保持引用同一性）
  decoder.hpp   递归下降解析器、DomVisitor、decode_* 与恢复扫描
  audit.hpp     TraceVisitor / StatsVisitor / FNV-1a
  json.hpp      DecodeResult -> JSON / 缩进文本渲染（引用与环保护）
  c_api.h       稳定 C ABI
  amf3.hpp      伞头文件
src/c_api.cpp, src/amf3_lib.cpp
tools/amf3dump.cpp
tests/amf_encoder.hpp, test_core.cpp, test_chunk_recovery.cpp, c_abi_smoke.c
bench/bench_throughput.cpp
```

## 设计取舍

- **流式核心 + 可选 DOM**：热路径是事件式递归下降解析，不强制构建对象树；
  `decode_buffer*` 提供方便的 DOM，引用以共享节点别名实现。
- **严格但可恢复**：默认严格报告；韧性模式用“候选标记 + 完整探测 +
  后续边界校验”做通用重同步，适合归档审计；带帧边界的调用方也可逐条消息
  调用 `decode_source` 自行恢复。
- **安全上限**：嵌套默认硬上限 128（可在 `Options` 调整）；字符串长度受
  U29 28 位长度域与 `max_string_bytes` 约束；所有表索引先校验后使用。
- **零依赖、可移植**：仅标准库；C++20；CMake 目标 `amf3::amf3`
  （静态）与 `amf3::amf3_shared`，并提供 `install` 规则。
