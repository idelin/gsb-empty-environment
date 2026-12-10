# w11-5091b39462

纯 Rust 标准库实现的 RFC 8949 CBOR 流式校验状态机，面向安全签名与模型清单校验宿主。仓库不依赖任何第三方 crate，也不使用 `unsafe`。

## 模式

- `Parser::strict()` / `Config::strict()`：确定性校验。拒绝不定长数组、映射、字节串和文本串；拒绝非最短整数/长度/标签编码；拒绝非最短 IEEE 754 浮点宽度；拒绝重复映射键；默认最大容器深度 1024。
- `Parser::streaming_compatible()` / `Config::streaming_compatible()`：RFC 8949 流式兼容。接受合法不定长容器以及不定长字节串/文本串分片和嵌套；仍拒绝保留头部、非法简单值、错误类型 chunk、非法 UTF-8、孤立或错位的 `0xff`、深度超限和结构 EOF。
- `Config` 提供 `with_max_depth`、`with_payload_block_size`、`with_duplicate_keys`、`with_canonical_integers`、`with_canonical_floats` 和 `allow_concatenated`，可组合出“接受不定长但仍强制键唯一/规范编码”的宿主策略。

## 流式 API

```rust
use w11_5091b39462::{EventCollector, Parser};

let mut parser = Parser::strict();
let mut events = EventCollector::new();

for chunk in input_chunks {
    parser.feed(chunk, &mut events)?;
}
parser.finish()?;
```

也可以传入闭包作为 `EventSink`。`Event` 覆盖整数、负数、布尔、空值、Undefined、简单值、三种浮点、标签、定长/不定长字符串及其确定性数据块、数组/映射开始与结束。字符串载荷按配置的固定逻辑块边界产出 `ByteData`/`TextData`；文本块只在 UTF-8 字符边界切分，因此调用方可以逐块写入哈希或签名核验器。

## 偏移与切分一致性

`Error.offset` 是相对于整个 CBOR 流的零基字节偏移。头部规范问题报告编码头部起点；非法简单值参数、非法 UTF-8 字节、错误 chunk 首字节、深度超限容器首字节、重复键第二份键的起点以及 `0xff` 均报告首个可定位的违法字节。提前 EOF 报告当前已消费流长度。

解析器只保留至多 9 字节头部参数、一个固定大小载荷块、UTF-8 跨块状态和显式容器栈；不会把输入重组为对象树。严格重复键索引保存当前映射的规范键字节，并在映射结束时释放。

## 验证

```sh
cargo test
cargo test --test streaming_parity
cargo build --release
```

集成测试覆盖整块、逐字节、固定块和确定性随机切分的事件序列与错误偏移等价性，包含 RFC 向量、跨包 binary16/`0xff`、不定长字符串分片、标签键、重复键、深度限制、非法简单值、UTF-8、EOF、200 KB 分块事件和 5 MB 闭包流式处理。
