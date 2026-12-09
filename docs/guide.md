# Ion 1.0 二进制流式解码状态机 — 交付说明

零第三方依赖、仅依赖 C++20 标准库的可嵌入 Amazon Ion 1.0 二进制流式解码器。
核心为头文件 `include/ion_stream/ion_stream.hpp`（`namespace ion`，header-only，
库本身不做任何动态内存分配），配套 CMake、测试、CLI 与性能/零分配工具。

## 目录

- `include/ion_stream/ion_stream.hpp`：解码器、事件模型、有界符号表、调用方工作区。
- `tests/test_main.cpp` + `tests/ion_test_support.hpp`：独立编码器预言机、
  190 项检查、分片等价/错误偏移/深度/UTF-8/切片/重置/模糊测试。
- `tools/ion_dump.cpp`：黑盒事件追踪 CLI（支持 `--chunk N`、`--prime SEED`）。
- `tools/ion_bench.cpp`：稳态吞吐基准（内含分配无关计数 Sink）。
- `tools/ion_noalloc.cpp`：拦截 C++ 分配器，证明热路径 `new` 次数为 0。
- `scripts/verify.sh`：Release + CTest + 零分配 + 300 MB/s 门禁 + ASan/UBSan 全流程。

## 构建与验证

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/ion_bench --mb 128 --iters 5     # 本机实测 BEST ~1.4 GB/s, AVG ~1.25 GB/s
./build/ion_noalloc                        # whole 与单字节喂入 new calls 均为 0

# 地址 + 未定义行为消毒（macOS 不支持 LeakSanitizer，脚本默认 detect_leaks=0）
cmake -S . -B build-san -DION_SANITIZE=ON
cmake --build build-san -j
ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
ctest --test-dir build-san --output-on-failure

# 一键全流程
bash scripts/verify.sh
```

本机（Apple clang 21, arm64）结果：Release CTest 2/2 通过；ASan+UBSan CTest 通过
（190 checks, 0 failures）；128 MiB 混合载荷稳态吞吐 BEST ≈ 1418 MB/s、
AVG ≈ 1249 MB/s，远高于 300 MB/s 要求。

## 快速使用

```cpp
#include "ion_stream/ion_stream.hpp"

struct MySink : ion::EventSink {
  void on_event(const ion::Event& e) override {
    // e.kind / e.offset / e.sid / e.text / e.i64 ...
    // e.text 仅在本次回调期间有效（指向调用方工作区/符号 arena/静态存储）。
  }
};

MySink sink;
ion::IonWorkspace workspace;                 // 固定大小 ~10.7 KiB（含 128 层栈、4 KiB 切片缓冲）
ion::FixedSymbolTable<8192, 65536> symbols;  // 受限本地符号表（SID/文本容量有界，无堆）
ion::IonLimits limits;                        // max_depth=128, slice_bytes=4096,
                                              // max_symbol_id=0x7FFFFFFF ...
ion::IonDecoder decoder(sink, workspace, symbols, limits);

decoder.feed(chunk_ptr, chunk_len);          // 任意分片边界，可逐字节调用
// ... 多个分片 ...
if (!decoder.finish()) {
  const ion::DecodeError& err = decoder.error();
  // err.code / err.offset / err.message；offset 为绝对流偏移
}
```

`feed(std::string_view)` 重载同样可用。解码器为单线程、一次性流对象；
`reset()` 可复位解析状态（符号表需自行 `reset_system()`，版本头会自动重置）。

## 事件与偏移约定

所有事件携带 `offset`（主 token 的绝对字节偏移，0 起）与必要的 `end`。
错误 `DecodeError::offset` 指向触发错误的确切字节；输入提前截断时报告当前流长度
（第一个缺失字节的位置）。偏移只依赖拼接后的完整流，因此整段、单字节、随机素数
分片产生的事件序列与报错偏移完全一致（测试对黄金向量、330 KB 富语料、约 5 KB
语料的**每个前缀**、3000 个随机字节串做了三种分片比对）。

事件种类（`ion::EventKind`）：`VersionMarker`、`SymbolTableReset`
（版本头 reason=0 / `imports` 引用 `$ion_symbol_table` 的重置 reason=1）、
`SymbolDeclared`、`SymbolTableUpdate`、`AnnotationListBegin/Annotation/
AnnotationListEnd`、`FieldName`、`ContainerBegin/ContainerEnd`、
`NullValue/BoolValue/IntValue/FloatValue/DecimalValue/TimestampValue/SymbolValue/
Padding`，以及字符串/二进制/Clob 的 `ValueBegin/PayloadSlice/ValueEnd`。

大载荷不缓存：string/blob/clob 按**与分片无关的固定逻辑片**
（`IonLimits::slice_bytes`，默认 4096）输出 `PayloadSlice`，片边界只由载荷长度
决定；跨片时在调用方工作区的单片缓冲内拼接。数值标量用工作区内的 base-1e9
在线累加器解码任意精度系数（默认上限约 2304 位十进制位，可在编译期
`IonWorkspace::kDecLimbs` 调整），超限给出 `NumericLimit` 精确位置错误。

## 覆盖的 Ion 1.0 线格式细节

- 四字节版本头 `E0 01 00 EA`：仅允许顶层；逐字节匹配，错字节即
  `IllegalVersionMarker`；版本头触发系统符号表（SID 1..9）重置。
- 类型/长度半字节描述符；低半字节 `0xE` 后接规范 VarUInt 长度；`0xF` 为类型化
  null（`0x0F` 为 `null`）；`0x0?`（type 0，非 `0x0F`）为变长 NOP 填充块，
  按声明长度跳过且不破坏父容器边界计数。
- VarUInt（终止位在末字节最高位、大端 7 位组、首组非零的最短规范编码）与
  VarInt（首字节 bit6 为符号、首组 6 位、其余 7 位；按容量做最短宽度校验，
  保留十进制负零语义，如 `C0`）。
- `Int`/`Symbol`/十进制系数/时间戳小数系数为**长度定界的固定大端
  sign-magnitude / UInt**（Int 首字节最高位为符号；SID 0 零载荷）。
- Float 支持长度 0/4/8（binary32 拓宽为 binary64）。
- Decimal = VarInt 指数 + 定长 Int 系数；Timestamp 按
  offset(VarInt)、year..second(VarUInt)、fraction_exponent(VarInt)、
  fraction_coefficient(Int 吃剩余字节) 顺序解析，校验字段范围与 hour/minute
  成对出现，并用官方向量校验（`80 0F D0 81 81 80 80 80` = 2000-01-01Z；
  `... C3 4C` = 2017-07-26T16:30:04.076Z；`42 C0 80` = 负零十进制）。
- 注解包裹：注解区长度 VarUInt + 定长 SID VarUInt 列表 + 恰好一个内层值；
  精确校验注解区与内层值不得越过包裹/父容器边界；直接嵌套注解报
  `NestedAnnotation`；`$ion_symbol_table` 注解必须包裹 struct。
- 本地符号表：`symbols` 字符串按 SID 10 起递增绑定（支持跨多个 LST 追加），
  VM 与 `imports:[{name:"$ion_symbol_table"}]` 触发重置；字段名/注解/符号值
  全部经 SID 解析，越界/未定义立即在 SID 首字节位置报错。
- Struct 字段名为裸 VarUInt SID；容器用绝对 `end` 边界驱动闭合，迭代式状态机
  无递归，默认 128 层（要求 ≥64），超深报 `DepthExceeded`。
- String 做增量 UTF-8 校验（含 overlong/surrogate/越界/截断），错误定位到
  具体字节；Blob/Clob 不做 UTF-8 限制。

## 资源与性能保证

- `sizeof(IonWorkspace) == 10672` 字节（`static_assert <= 64 KiB`），内含
  128 帧容器栈、4 KiB 规范切片缓冲、数值十进制 scratch、UTF-8 状态。
- 符号表为调用方提供的有界存储（示例 `FixedSymbolTable<8192, 65536>` 约
  128 KiB，属于题目允许的“受限本地符号表”例外），容量耗尽报
  `SymbolTableLimit`。
- 库代码不包含 `new/malloc/std::vector/std::string` 等堆分配；
  `tools/ion_noalloc` 用分配器计数证明 `feed+finish` 期间 `new` 调用为 0
  （整段与单字节两种喂法）。
- 热路径对 Payload/Skip 提供 `memcpy` 批量快路径，控制 token 仍走逐字节
  可恢复状态机；Release `-O3` 下 128 MiB 混合流稳态约 1.2 GB/s。
- 消毒：`-fsanitize=address,undefined` 全测试通过；头文件在
  `-std=c++20 -pedantic -Wall -Wextra -Wshadow -Wconversion -Werror
  -fno-rtti -fno-exceptions` 下语法检查通过。

## CLI 示例

```bash
./build/ion_dump sample.ion                 # 整段
./build/ion_dump --chunk 1 sample.ion       # 单字节分片
./build/ion_dump --prime 7 sample.ion       # 随机素数分片
# 三种输出应逐行一致；出错时 stderr: ERROR <code> offset=<n> message=...，退出码 2
```
