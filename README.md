# EVTX 取证解析静态库 (`libevtx`)

面向安全运营与主机取证场景的可嵌入 C++17 静态库，用于解析 Windows 事件日志
(`.evtx`) 原始二进制，并对篡改、截断、伪造校验和与畸形 BinXML 结构进行严格防御。
零第三方依赖，IEEE CRC32 自行实现，以
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译。

## 目录结构

- `include/evtx/evtx.h` — 唯一公开头文件：错误码、解析结果结构与库接口。
- `src/evtx_crc32.cpp` — 编译期生成表的 IEEE CRC32（多项式 `0xEDB88320`）。
- `src/evtx_parser.cpp` — `ElfFile` 文件头、`ElfChnk` 双重 CRC32、事件记录链表。
- `src/evtx_binxml.cpp` / `src/evtx_binxml.h` — BinXML 令牌流与模板环路/深度防御。
- `src/evtx_byte_reader.h` — 全部带边界检查的小端字节读取器。
- `tests/` — 零依赖单元测试与合成 EVTX 构造器（无需真实样本文件）。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

产物为静态库 `libevtx.a` 与测试可执行文件 `evtx_tests`。
若环境中的 `ar` 是 xcode-select 垫片，可显式指定
`-DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar
 -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib`。

## 防御性校验要点

1. **ElfFile 文件头（4096 字节）**
   - 签名 `ElfFile\0`、版本 `3.1`、`HeaderSize==128`、`HeaderBlockSize==4096`。
   - 偏移 124 校验和与 `CRC32([0,120))` 重算值比对。
   - 文件总尺寸必须精确等于 `4096 + NumberOfChunks * 65536`，乘法带溢出检查。
   - `Flags` 解码 `DIRTY(0x1)` / `FULL(0x2)` 状态位。
2. **ElfChnk 块（65536 字节）双重 CRC32**
   - 事件区校验：`CRC32(chunk[512:FreeSpaceOffset])`。
   - 块头校验：`CRC32(chunk[0:120] || chunk[128:512])`，跳过 120/124 两个校验字段。
   - `FreeSpaceOffset` 限定在 `[512, 65536]`。
   - 事件记录：魔数 `0x00002A2A`、`Size>=28`、末尾 `TrailingSize==Size`、
     `EventRecordID` 块内严格递增（可选连续 +1）、首尾 ID 与块头声明一致、
     跨块 ID 单调，任何记录均不得越出事件区。
3. **BinXML 防御解析**
   - 元素与模板嵌套深度独立计数，默认上限 32（可经 `EvtxParseOptions` 配置）。
   - 模板偏移必须落在块内；活动模板偏移栈检测自指与互指环路。
   - 替换符描述符数量上限 `4096`，防止资源耗尽。
   - 所有 UTF-16LE 名称/值读取均带边界检查，畸形令牌返回明确错误码而非崩溃。

## 公共接口

- `evtx::parseEvtx(data, size, options)` — 一次性解析整份映像，返回
  `EvtxParseResult`（含文件头、每个块与每条记录的元数据及错误位置）。
- `evtx::parseFileHeader(...)` / `evtx::parseChunk(...)` — 分阶段嵌入接口。
- `evtx::parseEvtxFile(path, options)` — 便捷文件加载接口。
- `evtx::crc32Ieee(...)` — 可复用的流式 CRC32 原语。
- `evtx::toString(EvtxError)` — 错误码的可读描述。

## 测试覆盖（36 个用例）

合法多块文件与双 CRC32、IEEE CRC32 标准向量、文件头/块头/事件区单字节篡改、
伪造校验和仍被结构性校验拦截、文件截断与尺寸不符、记录首尾尺寸不匹配、
记录越界与魔数损坏、`EventRecordID` 递减/跳跃/跨块抹除/与块头声明不符、
BinXML 元素与模板深度炸弹、模板自指/互指环路、模板偏移越界、
UTF-16 越界、未知令牌与不平衡元素等。测试在 AddressSanitizer 与
UndefinedBehaviorSanitizer 下均通过。
