# rtps_stream

零第三方依赖、C++20 的 OMG DDSI-RTPS 2.5 二进制流增量解码器。它面向车路协同总线录制回放和工业机器人通信审计场景，可在任意分块到达时保持与整段输入等价的解码结果，并且不会缓存 GB 级载荷。

## 能力范围

- 增量解析 20 字节 RTPS 魔数头：`RTPS`、主/次版本、2 字节厂商标识、12 字节 GUID 前缀。
- 连续遍历拼接的 RTPS 帧与子报文：
  - `PAD`（`0x01`）
  - `ACKNACK`（`0x06`）
  - `HEARTBEAT`（`0x07`）
  - `GAP`（`0x08`）
  - `INFO_TS`（`0x09`）
  - `INFO_DST`（`0x0e`）
  - `DATA`（`0x15`）
  - `DATA_FRAG`（`0x16`）
- 按每个子报文 flags 的 E 位独立切换多字节字段和 `octetsToNextHeader` 的端序。
- 校验 4 字节对齐、固定字段边界、ACKNACK bitmap 长度和内联参数 TLV 边界。
- 解析 DATA/DATA_FRAG 的 `extraFlags`、`octetsToInlineQos`、EntityId、SequenceNumber、分片元数据、内联参数列表和 `PID_SENTINEL`。
- 参数值与序列化载荷以 `ByteChunkEvent` 零拷贝分段回调；大载荷不进入解码器常驻缓冲。
- 未知子报文按 `octetsToNextHeader` 安全跳过；畸形输入报告精确偏移后扫描后续合法 `RTPS` 魔数恢复。
- 明确区分空流、仅含 RTPS 头的空帧、EOF 截断、带错误恢复和完全解析完成。

## 目录

- `include/rtps_stream/rtps_stream.hpp`：公共 C++20 API、事件和报告类型。
- `src/rtps_stream.cpp`：有界状态机和线格式解析实现。
- `tests/test_rtps_stream.cpp`：构造向量、逐字节/随机分块等价、错误偏移和恢复测试。
- `tools/rtps_dump.cpp`：文本/JSON 审计查看器，可读取文件或标准输入。
- `tools/rtps_bench.cpp`：流式吞吐和峰值 RSS 基准。
- `CMakeLists.txt`：静态库目标 `rtps_stream` 与别名 `rtps_stream::rtps_stream`。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试包含：

- 空流、20 字节空 RTPS 帧、各类截断；
- 非法魔数、非 4 字节对齐长度、ACKNACK/参数越界及魔数恢复；
- 全部目标子报文的大端/小端向量；
- 固定复杂流在 1、2、3、5、7、16、64、256、4096 等分块下与整段结果逐事件等价；
- 250 组固定种子随机流和随机分块属性测试；
- 近 1 MiB、16 个 60 KiB DATA 连续载荷的流式拼接校验。

## CMake 链接

在消费方工程中直接加入本仓库：

```cmake
add_subdirectory(/path/to/rtps-stream)

add_executable(audit_tool main.cpp)
target_link_libraries(audit_tool PRIVATE rtps_stream::rtps_stream)
target_compile_features(audit_tool PRIVATE cxx_std_20)
```

最小流式用法：

```cpp
#include <rtps_stream/rtps_stream.hpp>

#include <fstream>
#include <span>
#include <vector>

class AuditHandler : public rtps_stream::EventHandler {
public:
    void on_header(const rtps_stream::HeaderEvent& event) override {
        // 记录 event.offset / major_version / minor_version / vendor_id / guid_prefix
    }

    void on_submessage_start(const rtps_stream::SubmessageEvent& event) override {
        // event.offset、event.length_offset、event.end_offset、event.kind
    }

    void on_parameter(const rtps_stream::ParameterEvent& event) override {
        // event.id、event.length、event.offset、event.value_offset
    }

    void on_payload_data(const rtps_stream::ByteChunkEvent& chunk) override {
        // chunk.data 仅在回调期间有效；可直接写入审计存储或计算哈希
    }

    void on_error(const rtps_stream::DecodeError& error) override {
        // error.code、error.offset、error.end_offset、expected/actual
    }
};

int main() {
    AuditHandler handler;
    rtps_stream::Decoder decoder(handler);

    std::ifstream input("capture.rtps", std::ios::binary);
    std::vector<std::byte> buffer(64U * 1024U);

    while (input) {
        input.read(reinterpret_cast<char*>(buffer.data()),
                   static_cast<std::streamsize>(buffer.size()));
        const std::size_t count = static_cast<std::size_t>(input.gcount());
        if (count != 0) {
            decoder.feed(std::span<const std::byte>(buffer.data(), count));
        }
        if (!input) {
            break;
        }
    }

    const rtps_stream::FinishReport report = decoder.finish();
    return report.status == rtps_stream::FinishStatus::Complete ? 0 : 2;
}
```

也可以一次性送入连续缓冲：

```cpp
rtps_stream::FinishReport report = rtps_stream::decode_stream(stream, handler);
```

## 状态与错误偏移

`FinishReport::status` 取值：

- `EmptyStream`：从未收到字节。
- `EmptyFrame`：至少一个完整 RTPS 头，但没有完整子报文。
- `Complete`：所有输入按 RTPS 链完整解析。
- `CompleteWithErrors`：报告过畸形数据，但已跳过或重新同步到合法边界并走到 EOF。
- `Truncated`：EOF 时仍在等待 RTPS 头、子报文头、固定字段、参数或载荷。
- `Malformed`：出现非法魔数/严重错误且未恢复到合法 RTPS 帧。

`DecodeError::offset` 是主偏移：非法魔数为候选魔数起点；长度对齐错误为 `octetsToNextHeader` 字段偏移（子报文起点 + 2）；嵌套越界为相关字段或结构起点。`end_offset`、`expected`、`actual` 提供范围诊断。解码器不会因单个坏子报文终止，恢复后继续触发 `on_recovery`。

## 资源与性能

解码器只保留：

- 20 字节 RTPS 头和 4 字节子报文/参数头暂存；
- 单个控制子报文的完整小缓冲；由于 `octetsToNextHeader` 是 uint16，最大约 64 KiB；
- 少量当前状态和计数。

DATA/DATA_FRAG 的参数值与载荷按输入块直接回调，不复制到解码器内部大缓冲。当前 arm64 macOS 容器中，`rtps_bench` 以 1 GiB 流、4 KiB 分块和逐字节 FNV 校验的保守消费者路径测得约 643 MB/s，进程 `max_rss` 约 1.54 MiB：

```sh
./build/rtps_bench --bytes 1073741824 --chunk 4096 --require-mbps 400
```

## 审计工具

```sh
./build/rtps_dump capture.rtps
./build/rtps_dump --json capture.rtps | jq .
cat capture.rtps | ./build/rtps_dump --json
```

文本模式将事件写到标准输出、报告和错误写到标准错误；JSON 模式每行一个事件，最后输出 `report` 对象。存在截断或解码错误时工具返回非零状态，便于流水线集成。

## 协议边界说明

本库负责 RTPS 帧、子报文、内联参数 TLV 和分片元数据的可靠切分与审计透传；不解释 CDR 应用载荷或具体 DDS QoS 类型。嵌套在参数值中的 ParameterList 会按外层长度作为原始参数字节流交付，因此不会因内层结构未知或长度差异导致外层错位。
