# LAS 1.4 Streaming Parser

`las14-stream` 是一个仅依赖 C++17 标准库的 ASPRS LAS 1.4 无压缩二进制流解析库。它面向数十 GiB 级点云摄取宿主，支持任意传输分片、前向增量解析、有界内存和确定性事件输出。

## 能力

- 增量接收任意长度、任意边界的字节块，不要求回读或缓存整个 LAS 文件。
- 完整解析 375 字节 LAS 1.4 公共头、前置 VLR、点数据区和尾部 EVLR。
- 支持点格式 0–10，包括旧版三位回波位、新版四位回波/分类标志位、扫描角缩放、GPS、RGB、NIR 和 29 字节波形字段。
- 严格使用公共头中的 `Point Data Record Length` 推进每条点记录；格式标准长度之后的自定义扩展字节不会导致下一条记录错位。
- 点分片按固定点数和字节预算刷新，VLR/EVLR 负载按固定逻辑块交付；同一字节流在任意 `feed` 切分下产生相同的高层事件序列、字段、坐标和绝对偏移。
- 解析器自身的常驻缓冲有上界：公共头 375 字节、VLR/EVLR 头不超过 60 字节、单条点记录不超过 65535 字节、点分片和数据块均有上限。
- 对非法魔数、版本、点格式、记录长度、VLR 长度边界、VLR/点/EVLR 偏移冲突和 EOF 截断，返回绝对字节偏移、错误类别和说明并进入失败闭锁状态。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试覆盖全部点格式、逐字节切分、固定块切分、随机切分、关键边界切分、错误注入，以及紧凑样本的全部前缀截断位置。

生成约 1 GiB 压力样本并运行基准：

```sh
./build/las_generate /path/to/las-1g.las 22000000 16
./build/las_bench /path/to/las-1g.las --chunk 1048576
./build/las_bench /path/to/las-1g.las --chunk 1048576 --raw
```

`las_bench` 会输出点数、事件分片数、耗时、吞吐和 `getrusage` 的峰值 RSS 字段。库代码本身不依赖 POSIX；该 RSS 输出仅属于基准工具。

## 嵌入方式

将 `include/las14/las_stream.hpp` 和 `src/las_stream.cpp` 加入宿主构建，或链接 CMake 目标 `las14_stream`：

```cmake
add_subdirectory(path/to/las14-stream)
target_link_libraries(host PRIVATE las14_stream)
target_include_directories(host PRIVATE path/to/las14-stream/include)
```

最小文件摄取示例：

```cpp
#include "las14/las_stream.hpp"

#include <cstdio>
#include <iostream>
#include <vector>

class Consumer : public las14::EventHandler {
 public:
  void on_header(const las14::PublicHeader& header) override {
    std::cout << "format=" << static_cast<unsigned>(header.point_format)
              << " points=" << header.point_count << '\n';
  }

  void on_point_chunk(const las14::PointChunk& chunk) override {
    for (const las14::Point& point : chunk.points) {
      // point.x / point.y / point.z 已按 scale 和 offset 规范化。
      // point.offset 是该点记录在 LAS 逻辑流中的起始字节偏移。
      (void)point;
    }
  }
};

int main() {
  std::FILE* file = std::fopen("input.las", "rb");
  if (!file) return 1;

  Consumer consumer;
  las14::LasStreamParser parser(consumer);
  std::vector<unsigned char> buffer(1 << 20);

  while (true) {
    const std::size_t count =
        std::fread(buffer.data(), 1, buffer.size(), file);
    if (count == 0) break;
    if (!parser.feed(buffer.data(), count)) {
      const las14::ParseError& error = parser.error();
      std::cerr << "offset=" << error.offset
                << " code=" << las14::error_code_name(error.code)
                << " message=" << error.message << '\n';
      std::fclose(file);
      return 2;
    }
  }

  std::fclose(file);
  if (!parser.finish()) {
    const las14::ParseError& error = parser.error();
    std::cerr << "offset=" << error.offset
              << " code=" << las14::error_code_name(error.code) << '\n';
    return 2;
  }
  return 0;
}
```

## 事件模型

- `on_header(const PublicHeader&)`：一次，包含全部公共头字段和 375 字节原始头。
- `on_vlr_start` / `on_vlr_data` / `on_vlr_end`：前置 VLR 元数据、确定性负载块和结束事件。
- `on_point_chunk(const PointChunk&)`：规范化点分片；每个 `Point` 含原始整数坐标、缩放后坐标、全部位字段、角度原始值与角度值、GPS、颜色、NIR、波形字段、格式长度和自定义扩展长度。
- `on_evlr_start` / `on_evlr_data` / `on_evlr_end`：尾部 EVLR 事件。
- `on_complete(total_bytes, point_count)`：`finish()` 确认完整后触发。

回调中的 `ByteView` 和 `PointChunk` 只在回调调用期间有效；宿主需要异步保留时必须复制。若不需要完整原始点记录，可设置 `Options::include_raw_records = false`，此时 `PointChunk::raw_records` 为空。

## 错误偏移约定

- 魔数错误：报告第一个不匹配的签名字节。
- 版本或点格式错误：分别报告偏移 24、25 或 104 的字段首字节。
- 记录长度错误：报告偏移 105 的长度字段。
- VLR 长度越过 `Offset to Point Data`：报告该 VLR 长度前缀所在偏移。
- VLR 实际结束位置与点偏移不一致：报告公共头偏移 96。
- 点区结束位置与 `Start of first EVLR` 冲突：报告实际边界字节。
- 提前 EOF：报告当前已接收流的第一个缺失字节偏移，即截断位置。

任何错误后解析器进入失败闭锁；继续调用 `feed` 或 `finish` 不会恢复或越界读取。

## 目录

- `include/las14/las_stream.hpp`：公共 API、事件类型和配置。
- `src/las_stream.cpp`：前向状态机、小缓冲重组和字段解码。
- `tests/test_las_stream.cpp`：格式、切分等价性和故障注入测试。
- `tools/las_bench.cpp`：文件流吞吐与 RSS 基准。
- `tools/las_generate.cpp`：确定性大文件生成器。
- `examples/stream_consumer.cpp`：最小宿主嵌入示例。
