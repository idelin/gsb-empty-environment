# GGUF streaming state machine

零第三方依赖的 C++20 顺序 GGUF 解析组件。`gguf_stream::Parser` 按任意大小的
字节块增量喂入，可在任意字节边界暂停和恢复；单字节切分、不规则块大小与一次性
完整输入产生相同的规范化事件序列和校验结论。

核心特性：

- 魔数、版本、张量/元数据计数、UTF-8 字符串、递归类型数组、张量描述表、
  对齐填充和连续权重载荷的显式状态机。
- 数组嵌套硬上限 16；计数和长度受 `Config` 安全上限约束，超限在事件和大块
  存储分配之前失败。
- 默认对齐 32，可通过 `Config::alignment` 自定义；也可识别元数据中的
  `general.alignment`。严格模式校验二次幂对齐、零填充、首偏移为 0、偏移按
  “前一张量载荷大小向上对齐”连续排列。
- 解析器自身只含定长装配块和 16 层栈，`sizeof(Parser) <= 64 KiB` 有编译期
  断言；不按计数或模型大小分配工作内存。字符串/载荷以固定规范化块回调，
  调用方可以流式哈希或落盘，不必缓存多吉字节权重。
- 无第三方依赖，仅使用 C++20 标准库。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

跨边界畸形流与消毒压测：

```sh
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-asan -j
ctest --test-dir build-asan --output-on-failure
```

可执行工具：

- `gguf_tests`：格式构造、事件一致性、深度/计数/填充/偏移拒绝测试。
- `gguf_fuzz`：确定性跨边界随机畸形流压测。
- `gguf_inspect <file.gguf>`：打印结构化事件和校验报告。
- `gguf_stress [bytes] [chunk] [alignment]`：生成并流式解析合成权重，验证有界工作内存和哈希结论。

## API 接入

```cpp
#include "gguf_stream/parser.hpp"

class RuntimeHandler : public gguf_stream::EventHandler,
                       public gguf_stream::TensorLayoutSource {
public:
    const gguf_stream::TensorLayoutEntry* tensor_layout(uint64_t index) const override;
    void on_tensor_info(const gguf_stream::TensorInfo& info) override;
    void on_tensor_data(const gguf_stream::PayloadDataInfo& block) override;
};

gguf_stream::Config config;  // 默认 alignment=32、深度上限=16、严格偏移与零填充
RuntimeHandler handler;
gguf_stream::Parser parser(config, handler, &handler);

for (std::span<const std::byte> chunk : flash_chunks) {
    if (parser.feed(chunk) == gguf_stream::Status::Failed) {
        // parser.error() 给出 ErrorCode、字节偏移和静态错误说明。
        break;
    }
}
parser.finish();
```

字符串和载荷回调中的 `std::span` 指向解析器内部固定块，仅在回调期间有效；
需要保留内容时由调用方复制或流式哈希。解析器不按元数据数量、张量数量或模型
字节数分配工作内存；若只需要头部/元数据事件，可向构造函数传入 `layout=nullptr`，
此时权重区以规范化数据块透传。需要逐张量填充/偏移帧时，由 `on_tensor_info`
收集 `TensorLayoutEntry` 并实现 `TensorLayoutSource`。

公共头文件：`include/gguf_stream/parser.hpp`。
