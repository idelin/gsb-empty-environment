# npy_stream

`npy_stream` 是一个 C++20、零外部依赖的 NPY v1/v2/v3 流式解帧库。它面向异步数据加载宿主：调用方把管道读到的任意长度字节块送入 `npy_stream::Decoder`，解码器在同一个连续字节流中发现并解出多个拼接的 NPY 帧。

## 特性

- 逐字节可恢复状态机：魔数、版本、2/4 字节小端头长度、字典字面量和载荷全部可以在任意字节处切开。
- 内建字典字面量解析，不使用正则、脚本解释器或第三方库；支持单/双引号、键顺序变化、尾随逗号、单元素元组、空元组和换行前的空白填充。
- 在首个载荷字节被消费前完成校验：字典语法、`descr`/`fortran_order`/`shape` 完整性、维度溢出、载荷字节数溢出、`fortran_order=true` 以及声明头长度与最终换行符不符都会立即失败。
- C 顺序矩阵按调用方设置的“每次回调包含多少行”输出。完整切片直接引用输入缓冲区；跨输入块的切片只使用解码器内固定的 32 KiB 暂存区，不分配堆内存。
- 单字节输入与整帧输入产生相同的帧元数据、切片边界、切片内容与错误码。
- 所有解析状态和非载荷元数据使用固定数组存储；热路径无 `new`、无容器扩容、无异常。

## 使用

```cpp
#include "npy_stream.hpp"

#include <span>

struct Host {
    static bool on_slice(void* context, const npy_stream::FrameView& frame,
                         const npy_stream::SliceView& slice) noexcept {
        auto* sink = static_cast<Host*>(context);
        (void)frame;
        sink->consume(slice.bytes());   // 仅在回调期间有效
        return true;
    }

    void consume(std::span<const std::uint8_t> bytes);
};

npy_stream::Callbacks callbacks{};
callbacks.context = &host;
callbacks.on_slice = &Host::on_slice;

npy_stream::Decoder decoder(callbacks, /* rows per slice = */ 1);
decoder.feed(pipe_chunk);                  // 可被切在任意位置
if (!decoder.ok()) {
    const npy_stream::Error error = decoder.error();
}
decoder.finish();                          // 输入结束时调用；非帧边界则报错
```

`rows_per_slice` 以第一维为行轴：二维矩阵的一行是 `shape[1] * itemsize` 字节；一维数组的一行是一个元素；零维标量视为一行。最后一个切片可以小于该粒度。

`on_frame_begin` 在头通过全部校验后、载荷开始前调用；`on_frame_end` 在该帧最后一个载荷字节之后调用。`on_frame_begin`、`on_slice`、`on_frame_end` 都可返回 `false` 终止流，此时错误为 `Error::sink_aborted`。

`FrameView` 中的 `shape()`、`dtype()` 和 `SliceView` 中的 `bytes()` 仅在当前回调期间有效。宿主如需保留元数据或载荷，应在回调中复制。

## 约束

- 只支持 C 顺序（行优先）载荷；`fortran_order` 为 `True` 时在载荷前返回 `fortran_order_unsupported`。
- 默认内部载荷暂存区为 32 KiB。若 `min(rows_per_slice, rows) * row_bytes` 超过暂存容量，则在载荷前返回 `slice_size_unsupported`，从而保证整帧与任意分块输入的切片序列一致；调用 `set_slice_storage()` 可提供宿主自有的大容量暂存区，解码器本身仍不分配堆内存。
- 最多保存 256 个维度。NumPy 常规矩阵远低于此上限。
- 支持常见数值 dtype 描述（`b/i/u/f/c`）、定长字符串/字节串/void（`S/U/V`）、日期时间（`M/m`）；结构体和对象 dtype 在载荷前拒绝。
- 解码器本身不支持重入；一个管道流使用一个 `Decoder` 实例即可。不同实例之间没有共享可变状态。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/npy_stream_bench
```

CMake 目标为 `npy_stream`（别名 `npy_stream::npy_stream`、`npy::npy`）。

测试覆盖 v1/v2/v3 拼接、单/双引号、空白填充、尾随逗号、单元素与零维 shape、所有切分位置、32 KiB 边界、错误前置不触碰载荷、回调中止、截断流及 dtype 元数据。基准使用 64 MiB 载荷并校验实际透传吞吐。
