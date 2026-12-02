# zmtp — 零依赖 C++17 ZMTP 3.1 帧编解码与多跳信封路由库

一个可嵌入的、零外部依赖（仅 C++17 标准库）的异步消息传输层实现：

- 完整实现 **ZMTP 3.1**（RFC 37，NULL 机制）握手问候头（64 字节 Greeting）与
  `READY` Command/Metadata 编解码；
- 流式增量解析 **Message/Command 帧**的 `MORE(0x01)` / `LONG(0x02)` /
  `COMMAND(0x04)` 标志位，以及 **1 字节 / 8 字节大端长度**编码；
- 解析器按字节累积、状态机推进，支持**任意字节边界拆包**（逐字节、随机分片），
  并把多帧消息组**原子化**交付（最后一个 `MORE=0` 帧到达前绝不回调）；
- 路由层实现 **ROUTER/DEALER** 语义：ROUTER 自动压入/剥离对端 Routing ID 帧、
  多对等体公平收发、显式 Identity（READY 元数据 `Identity`/`Routing-Id`）、
  `ROUTER_HANDOVER` 身份冲突拒绝/替换、`ROUTER_MANDATORY` 不可达报错或静默丢弃、
  按对端 HWM 整条多帧消息丢弃且不留残帧；
- 内置确定性的**分片字节管道**与协作式 reactor（`Context::pump()`），可在进程内
  构建任意 `ROUTER-DEALER` 级联代理拓扑，验证**多层嵌套信封栈原样保留、逐跳剥层、
  原路返回**。

库本身不依赖任何线程/网络：协议层（`FrameDecoder`/`ZmtpSession`）是 sans-I/O 的，
`BytePipe` 是可替换的字节传输模型；接入真实 TCP/Unix socket 时，只需把收到的字节
`feed()` 进 session，并把 `encodeMessage()`/`initialBytes()` 产出的字节 write 到 fd。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

可选开关：`-DZMTPP_BUILD_TESTS=ON/OFF`（默认 ON）、`-DZMTPP_BUILD_EXAMPLES=ON/OFF`
（默认 ON）。库目标为静态库 `zmtp`，公共头在 `include/zmtp/`，伞头文件
`#include <zmtp/zmtp.hpp>`。

运行三跳级联演示：

```bash
./build/examples/zmtp_three_hop_demo
```

演示输出中，服务端收到的嵌套信封为
`[proxy2-back, proxy1-back, client-7, "", "hello over three hops"]`，
应答沿栈逐跳剥离后客户端收到 `["", "reply along the original path"]`。

## 目录结构

```
include/zmtp/
  types.hpp            Message（多帧组）、Bytes、SocketType、SendStatus
  codec.hpp/.cpp       帧编码 + FrameDecoder 流式解析 + MessageAssembler 原子组
  greeting.hpp/.cpp     64 字节 ZMTP 3.1 Greeting 编解码 + GreetingReader
  command.hpp/.cpp      Command 帧、Metadata、READY（Socket-Type/Identity）
  pipe.hpp/.cpp         Rng（splitmix64）、ShardPolicy、分片 BytePipe
  session.hpp/.cpp      ZmtpSession：Greeting+READY 握手、帧事件状态机
  socket.hpp/.cpp       Socket（ROUTER/DEALER）、选项、路由/HWM/身份冲突
  context.hpp/.cpp      Context reactor、Link（ZMTP 链路 + 出箱 + 线日志）
  proxy.hpp/.cpp        Proxy：ROUTER<->DEALER 透明双向中继
  zmtp.hpp              伞头文件
src/                    上述实现
tests/
  test_codec.cpp            标志位/长短长度精确字节、尺寸往返、全分片粒度、原子性、错误
  test_greeting_command.cpp  Greeting 128 位精确十六进制、增量读取、READY/Metadata 字节
  test_session_pipe.cpp     两个 Session 经对抗分片管道双向交换多帧组
  test_router.cpp           信封压/剥、多对等体、自动 ID、HANDOVER、MANDATORY、HWM
  test_three_hop.cpp         三跳级联：应用层栈 + 每条链路双向线字节栈核验
  test_stress.cpp            12 组随机分片级联 + 6 对扇出 + 多档 HWM 参数
examples/demo_three_hop.cpp 可运行的三跳演示
```

## 核心 API 速览

```cpp
using namespace zmtp;

// 1) 纯编解码：任意字节块增量喂入
FrameDecoder decoder(/*maxFrameBytes=*/64u << 20);
decoder.feed(chunk.data(), chunk.size());
Frame frame;
while (decoder.nextFrame(frame)) {
    // frame.more / frame.command / frame.payload
}

// 原子多帧组：完整组才回调
MessageAssembler assembler([](Message msg) { /* 整组交付 */ });
assembler.feed(bytes);

// 2) 进程内路由拓扑（三跳级联的最小形态见 tests/test_three_hop.cpp）
Context ctx;
Socket& client = ctx.createSocket(SocketType::Dealer, dealerOptions("C"));
Socket& front1 = ctx.createSocket(SocketType::Router, {});
Socket& back1  = ctx.createSocket(SocketType::Dealer, dealerOptions("B1"));
ctx.connect(client, front1, LinkOptions{/*shard=*/ShardPolicy::adversarial(1, 7)});
ctx.connect(back1, front2 /*...*/, {});
Proxy proxy1(front1, back1);

for (int round = 0; round < 100; ++round) {
    ctx.pump();      // 推进所有 ZMTP 链路（字节分片 -> 解析 -> 入套接字队列）
    proxy1.pump();   // ROUTER 收信原样转发给 DEALER，回程同理
    // 应用侧用 socket.recv()/send() 处理信封；ROUTER 消息首帧为 Routing ID
}
```

## 语义说明（与 ZeroMQ 对齐的部分）

- **信封栈**：正向每经过一个 ROUTER，其连接对端的 Routing ID 被压到消息最前；
  中间 `ROUTER-DEALER` 代理逐字转发整组，因此三跳后服务端看到
  `[B2, B1, C, <客户端原始帧...>]`。回程时每个 ROUTER 取首帧寻址并剥离，
  栈逐层展开，应答严格沿原路径返回。
- **身份冲突**：默认 `routerHandover=false` 时，重复 Identity 的新连接被拒绝
  （`identityRejectCount()`）；置 `true` 时新连接接管该 Routing ID，旧链路关闭
  （`handoverCount()`）。
- **不可达**：ROUTER 发送首帧 RID 无对应对等体时，`routerMandatory=true` 返回
  `SendStatus::Unreachable` 并累计 `mandatoryErrorCount()`；否则返回
  `SendStatus::SilentDrop` 并累计 `silentDiscardCount()`。
- **HWM**：每个 ROUTER/DEALER 选项 `hwm` 按“对端连接上的完整多帧消息组数”计数；
  队列已满时新组在编码前整体丢弃（`SendStatus::HwmDrop`），不会有任何帧进入线路，
  接收端的原子组装配也保证不会出现半条消息。
- **协议字节**：Greeting 签名 `FF 00*8 01` + 版本 `03 01` + 20 字节机制名
  （`NULL` 补 NUL）+ as-server + 31 保留零；帧标志与长度编码、READY 元数据
  （`name-len u8 | name | value-len u32BE | value`）均按 RFC 37 实现并由
  精确字节测试锁定。

## 验证矩阵

| 需求 | 测试 |
| --- | --- |
| Greeting 精确字节/增量解析/错误 | `test_greeting_command` |
| 标志位、1/8 字节长度、精确帧字节 | `test_codec` |
| 任意字节边界拆包（1..48 固定粒度 + 随机 + 逐字节） | `test_codec`、`test_session_pipe` |
| 多帧组原子交付、残组不回调 | `test_codec` |
| Session + 分片管道双向多帧（含空帧/300B/10KB 长帧） | `test_session_pipe` |
| ROUTER 压入/剥离 RID、多对等体、自动 ID | `test_router` |
| `ROUTER_HANDOVER` 拒绝/替换 | `test_router` |
| `ROUTER_MANDATORY` 报错 / 静默丢弃 / 空消息 | `test_router` |
| HWM 整条丢弃、线字节无残帧、排空恢复 | `test_router`、`test_stress` |
| 三跳级联信封栈零错配 + 原路返回（应用层 + 六条线字节日志） | `test_three_hop` |
| 随机分片/随机拓扑/扇出/HWM 参数浸泡 | `test_stress` |

全部测试在 Debug、Release `-Werror -Wall -Wextra -Wpedantic -Wshadow` 以及
AddressSanitizer + UndefinedBehaviorSanitizer 下均通过。
