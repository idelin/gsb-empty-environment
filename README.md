# GSB Media Verification Library

零外部依赖的 C++17 安防视频网关核验库，用于直接检查 RTSP-over-TCP 交错流以及
SRTP/SRTCP 帧。库内置 SHA-1 与 HMAC-SHA1，只依赖 C++ 标准库，可作为静态库嵌入
媒体代理核心。

## 能力范围

- RTSP/RFC 2326 增量切分：严格识别文本信令与 `$ + channel + uint16 BE length + payload`
  交错帧，处理 TCP 分包、跨包截断、帧长上限和未注册 channel。
- RTSP 信令策略：拒绝重复/冲突 `Content-Length`、非法头部语法、CRLF 注入产生的
  越权 `Transport`/`Session` 头，以及 `rtsp://host/../../admin`、编码变体和 origin-form
  路径穿越。
- SETUP 协商：从合法 `Transport: ...;interleaved=0-1` 自动注册 channel 范围，也支持
  调用方显式注册。
- SRTP/RFC 3711：解析 12 字节 RTP/SRTP 头及 CSRC、扩展头边界；按 Appendix A 的
  `ROC || SEQ` 分支估计 48 位索引；使用 64 位位图滑动窗口拦截重复和落后窗口包。
- SRTP 认证：使用 HMAC-SHA1-80 重算标签，认证输入为
  `RTP 头 + 已认证载荷 + 4 字节大端 ROC`，并进行常量时间比较。
- SRTCP：解析尾部 `E || 31-bit Index` 与 10 字节标签；强制 `E=1`，拒绝明文降级；
  Index 严格单调；HMAC 输入为不含标签的完整 SRTCP 包（包含 `E||Index` 控制字）。
- 对极端前跳和 ROC 失步设置会话级策略；`SrtpSession` 默认拒绝单次索引前跳超过
  64 的 SEQ 跳变，返回 `RocDesync`，阈值可通过构造参数调整。

本库负责解析、策略判定、重放防护和完整性核验，不包含 AES 解密或 SRTP 密钥派生；
密钥由媒体代理通过既有安全密钥管理流程提供。

## 目录

- `include/gsb/`：公开 C++17 API。
- `src/`：SHA-1/HMAC、RTSP、SRTP、SRTCP 实现。
- `tests/test_main.cpp`：无第三方测试框架的单元测试。
- `CMakeLists.txt`：静态库与 CTest 构建。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/gsb_tests
```

仓库的库和测试目标均使用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

也可以直接编译测试：

```sh
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
  tests/test_main.cpp src/common.cpp src/sha1.cpp src/hmac_sha1.cpp \
  src/rtsp.cpp src/srtp.cpp src/srtcp.cpp -o gsb_tests
./gsb_tests
```

## 快速使用

### RTSP 交错流

```cpp
#include "gsb/gsb.h"

gsb::RtspStreamDemuxer demux;

// 可多次写入任意 TCP 段；内部保留未完成文本头或交错帧。
if (!demux.feed(chunk.data(), chunk.size())) {
    // 读取 Status::code，例如 ChannelNotRegistered / FrameTooLarge。
}

if (!demux.finish()) {
    // 流结束时仍有截断帧或不完整 RTSP 文本。
}

for (const gsb::RtspEvent& event : demux.take_events()) {
    if (event.type == gsb::RtspEventType::TextMessage) {
        const auto& message = event.text;
        // SETUP Transport 中的 interleaved 范围已自动注册。
    } else {
        const auto& frame = event.frame;
        // frame.channel / frame.length / frame.payload
    }
}
```

也可以显式注册 channel：

```cpp
demux.channels().register_range(0, 1);
```

### SRTP 核验

```cpp
gsb::SrtpSession srtp_session;  // 默认 ROC=0，前跳策略为 64
gsb::SrtpHeaderInfo header;
gsb::Status status = srtp_session.verify(
    packet.data(), packet.size(), auth_key.data(), auth_key.size(), &header);

if (status.code == gsb::ErrorCode::AuthMismatch) { /* 丢弃 */ }
if (status.code == gsb::ErrorCode::SrtpReplay) { /* 重放 */ }
if (status.code == gsb::ErrorCode::SrtpIndexStale) { /* 落后窗口 */ }
if (status.code == gsb::ErrorCode::RocDesync) { /* 异常跳变 */ }
```

无状态调用可显式传入估计出的 ROC，并挂接 `gsb::SrtpReplayGuard`：

```cpp
gsb::SrtpReplayGuard guard;
gsb::Status status = gsb::verify_srtp_packet(
    packet.data(), packet.size(), key.data(), key.size(), roc, nullptr, &guard);
```

### SRTCP 核验

```cpp
gsb::SrtcpSession srtcp_session;
gsb::SrtcpPacketInfo info;
gsb::Status status = srtcp_session.verify(
    packet.data(), packet.size(), auth_key.data(), auth_key.size(), &info);

// E=0 时返回 SrtcpPlaintext；重复 Index 返回 SrtcpIndexReplay；
// 倒序 Index 返回 SrtcpIndexStale；标签错误返回 AuthMismatch。
```

## 测试覆盖

`tests/test_main.cpp` 包含 8 组测试，覆盖：

- RFC 2202 HMAC-SHA1 已知向量与 SHA-1 标准摘要。
- 合规 RTSP SETUP + `interleaved=0-1` + SRTP/SRTCP 帧，以及逐段分包重组。
- 截断交错帧、超大 length、未注册 channel、channel 范围注册。
- 重复冲突 `Content-Length` 走私、CRLF 注入 `Transport`/`Session`、重复保护头。
- 绝对路径、编码路径、origin-form 和反斜杠路径穿越；合法 PLAY Session。
- 固定 SRTP HMAC-SHA1-80 向量、RTP 字段、标签篡改和错误密钥。
- SRTP 扩展头/CSRC 越界和短包。
- Appendix A ROC/SEQ 回绕、64 位窗口重复与过期、极端跳变 ROC 失步。
- 固定 SRTCP 认证向量、Index 严格单调、重复/倒序和 `E=0` 明文降级。

最近一次验证使用严格标志构建，并通过 `ctest`、直接编译运行以及
AddressSanitizer/UBSan 构建运行。
