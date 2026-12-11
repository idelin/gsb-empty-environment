# WARC Stream Decoder

纯 C++20、零第三方依赖的增量 WARC 1.0 / WARC 1.1 流式解码与档案校验库。
解析器不缓存整条记录或载荷，适合顺序读取数十 GiB 未压缩 WARC 流，并可按任意
大小分片喂入。

## 功能范围

- 识别并严格校验 `WARC/1.0`、`WARC/1.1` 起始行，起始行必须使用 CRLF。
- 大小写不敏感的头字段名；支持 RFC/HTTP 风格的 SP/HT 多行折叠续行，折叠值
  规范化为单个空格分隔。
- 校验强制字段：`WARC-Type`、`WARC-Record-ID`、`WARC-Date`、`Content-Length`。
- 识别标准记录类型；未知但非空的扩展类型保留为 `RecordType::Unknown`。
- 校验 ISO 8601 UTC 时间戳、十进制 `Content-Length`、`uint64_t` 溢出和
  “头部偏移 + 长度”溢出。
- 增量校验 `WARC-Block-Digest` 与 `WARC-Payload-Digest`，内置 SHA-1/SHA-256，
  接受 WARC 常见 Base32，以及 Base16/Hex 和 Base64 形式。
- 任意尺寸二进制载荷通过 `payload` 回调分块透传；回调中的 `ByteSpan` 只在回调
  期间有效，`payload_offset` 为该块在整个 WARC 字节流中的绝对偏移。
- 声明长度耗尽后严格匹配记录尾 `CRLF CRLF`；尾定界错误会给出尾起点和实际错误
  字节偏移。
- 解析 `WARC-Segment-Number`、`WARC-Segment-Origin-ID`、
  `WARC-Segment-Length`，以及 `WARC-Concurrent-To`、`WARC-Refers-To`、
  `WARC-Warcinfo-ID`、`WARC-Target-URI` 等关联字段。
- 非法版本行、畸形头、缺失/重复必选头、长度溢出、尾定界缺失等致命错误均携带
  零基字节偏移；解析器随后扫描下一个完整合法版本行并通过 `recovered` 回调恢复。
- `finish()` 区分 `Empty`（零字节流）、`Clean`、`CompletedWithErrors` 和
  `Truncated`；零长 `Content-Length` 是合法记录，不等同于截断。
- 头部缓冲有上限，载荷不累积；默认配置下解析器常驻工作内存为 KiB 级，基准进程
  峰值 RSS 约 1.5 MiB（64 KiB 读块）至 2.5 MiB（1 MiB 读块）。

## 构建与测试

要求 CMake ≥ 3.16 和支持 C++20 的编译器（已用 Apple Clang 21 验证）。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

CMake 选项：

- `WARC_BUILD_TESTS=ON`：构建 `warc_tests` 并注册 CTest。
- `WARC_BUILD_CLI=ON`：构建 `warc-validate`。
- `WARC_BUILD_BENCHMARKS=ON`：构建 `warc-benchmark`。

测试覆盖规范记录、WARC 1.0/1.1、折叠头、二进制载荷、SHA 已知向量、摘要不匹配、
空流、零长载荷、各类截断、错误偏移、恢复位置，以及 1..64 字节固定分片和逐字节
喂入与整段解析的等价性。测试也在 AddressSanitizer + UndefinedBehaviorSanitizer
下通过。

## 命令行校验

```sh
# 校验文件并输出人类可读摘要；错误打印到 stderr
./build/warc-validate archive.warc

# JSON 摘要和错误数组
./build/warc-validate --json archive.warc

# 从标准输入流式读取，使用 1 MiB 块
cat archive.warc | ./build/warc-validate --chunk-size=1M

# 只解析摘要字段格式，不计算/比对摘要
./build/warc-validate --no-verify-digests archive.warc
```

退出码：`0` 干净；`1` 存在解析、截断或摘要错误；`2` 用法或文件读取错误；
`3` 输入为空流。

## 库 API 示例

```cpp
#include "warc/warc.hpp"

#include <array>
#include <fstream>
#include <iostream>

int main(int argc, char** argv) {
  warc::Events events;

  events.error = [](const warc::ParseError& error) {
    std::cerr << error.offset << ": " << warc::error_code_name(error.code)
              << " " << error.message << '\n';
  };

  events.payload = [](std::uint64_t offset, warc::ByteSpan chunk) {
    // 例如写入下游文件、HTTP 上传器或校验管线；不要保存 chunk 指针。
    (void)offset;
    std::cout.write(reinterpret_cast<const char*>(chunk.data()),
                    static_cast<std::streamsize>(chunk.size()));
  };

  warc::Parser parser(std::move(events));
  std::ifstream input(argv[1], std::ios::binary);
  std::array<char, 64 * 1024> buffer{};

  while (input) {
    input.read(buffer.data(), buffer.size());
    const std::streamsize count = input.gcount();
    if (count > 0) {
      parser.feed(warc::ByteSpan(
          reinterpret_cast<const std::uint8_t*>(buffer.data()),
          static_cast<std::size_t>(count)));
    }
  }

  const warc::FinishResult result = parser.finish();
  return result.status == warc::FinishStatus::Clean ? 0 : 1;
}
```

也可以直接使用文件适配器：

```cpp
warc::FinishResult result =
    warc::parse_file("archive.warc", std::move(events));
```

## 偏移与恢复约定

- 所有偏移均为从第一次 `feed` 的字节 0 开始的绝对零基偏移。
- 版本行/头字段错误指向对应行或字段起始字节。
- 缺少必选头时，`offset` 指向结束头部块的空行起始位置。
- `Content-Length` 非法或溢出时，`offset` 指向 `Content-Length` 字段起始。
- 尾定界错误的 `offset` 是声明载荷之后的尾定界起点，`detail_offset` 是首个
  不匹配字节。
- 致命错误后，解析器丢弃当前失步记录的剩余语义并扫描下一个
  `WARC/1.0\r\n` 或 `WARC/1.1\r\n`；找到后触发 `recovered(next_offset)`，
  后续记录继续解析。
- 摘要不匹配属于记录级完整性错误：该记录的帧边界仍会正常走完，
  `record_end` 仍会触发，`Record::digest_ok` 为 `false`，同时产生错误事件。

## 性能与内存

基准程序不生成磁盘文件，而是用固定 64 KiB 模式块构造单条超大记录并反复喂入：

```sh
./build/warc-benchmark --bytes 1073741824 --chunk 65536
./build/warc-benchmark --bytes 1073741824 --chunk 1048576
./build/warc-benchmark --bytes 536870912 --digest
```

核心载荷路径为零拷贝快路径：未启用摘要时，解析器只维护剩余长度、尾匹配状态和
回调边界；启用 SHA-1/SHA-256 时会增量读取载荷计算摘要。基准会遍历每个载荷字节
做累加校验并输出 `throughput_mib_s` 与 `max_rss_mib`。在当前共享主机高负载下
数值会波动；功能正确性由 CTest/Sanitizer 保证，推荐在目标验收机上用同一命令复测。

本机 arm64 macOS + Apple Clang 21、Release 构建的一次实测：

```text
$ ./build/warc-benchmark --bytes 1073741824 --chunk 65536
status=clean
records=1
errors=0
forwarded_payload_bytes=1073741824
elapsed_seconds=0.255608
throughput_mib_s=4006.137559
max_rss_mib=1.546875
```

另用 Node 在 `TMPDIR` 生成 256 MiB 未压缩 WARC，`warc-validate --no-verify-digests`
读取真实文件并完成校验，`/usr/bin/time` 测得约 `0.38s` real、状态 `clean`。
同一构建的 `ctest` 全部通过；`build-asan/warc_tests` 在
`ASAN_OPTIONS=detect_leaks=0` 下通过 AddressSanitizer + UndefinedBehaviorSanitizer。

## 目录

- `include/warc/warc.hpp`：公共 API、事件、记录与错误模型。
- `include/warc/warc_file.hpp`：固定块文件读取适配器。
- `src/warc_parser.cpp`：增量状态机与恢复逻辑。
- `src/digest.cpp`、`src/digest.hpp`：SHA-1/SHA-256 与摘要编码解码。
- `src/warc_file.cpp`：`ifstream` 分块读取。
- `src/warc_cli.cpp`：`warc-validate`。
- `tests/test_warc.cpp`：无外部测试框架的 CTest 单元/等价性测试。
- `benchmarks/warc_benchmark.cpp`：吞吐与 RSS 基准。
