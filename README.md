# ftrace_audit

`ftrace_audit` 是一个零第三方依赖的 C++17 静态库，用于在摄取 Linux
`ring_buffer` 原始子缓冲区页流之前执行静态取证审核。它只读取调用方提供的
连续页字节，不依赖内核头文件、系统调用或外部解析器。

## 能力

- 校验 `page_size` 为 `4096..65536` 的 2 的幂次，并解析每页 16 字节
  `buffer_data_page` 头。
- 从 `commit` 中分离 `RB_MISSED_EVENTS` 与 `RB_MISSED_STORED`，掩出
  `commit_len = commit & 0x3FFFFFFF`；拒绝高 32 位、非法标志组合、未对齐
  长度和越过 `page_size - 16` 的长度。
- 严格模式下扫描未提交页尾，拒绝 `PAGE_TAIL_SMUGGLING`。
- 精确解析内联事件、显式长度事件、`PADDING`、`TIME_EXTEND` 与
  `TIME_STAMP`，并扫描所有填充区的隐藏非零字节。
- 维护跨事件、跨页的 64 位单调时钟，检查回退、溢出和可配置的最大跳变。
- 校验每条数据事件的 8 字节 `trace_entry` 头、事件类型白名单和调用方声明的
  最小载荷尺寸。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库和测试均使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror`（MSVC 下使用
`/W4 /WX`）构建。

## 接口

```cpp
#include <ftrace_audit/ftrace_audit.h>

const ftrace_audit::EventTypeRule rules[] = {
    {10, 12},  // trace_entry + 4-byte event body
    {11, 32},
};

ftrace_audit::AuditPolicy policy;
policy.event_types = rules;
policy.event_type_count = 2;
policy.reject_nonzero_page_tail = true;
policy.max_clock_jump_ns = 1000000000ULL;

ftrace_audit::AuditResult result =
    ftrace_audit::audit_ring_buffer_pages(pages, pages_size, 4096, policy);
if (!result.accepted()) {
    const ftrace_audit::Finding& first = *result.first_error();
    // first.error, first.page_index, first.page_offset, first.detail
}
```

`EventTypeRule::minimum_payload_size` 指数据事件载荷总字节数，包含 8 字节
`trace_entry`。空白名单是默认拒绝：任何数据事件都会返回
`UNKNOWN_EVENT_TYPE`。

## 格式约定

- 所有整数均为小端。
- 页头 `time_stamp` 是页时钟基准；后续页页头不得小于上一页结束时的时钟。
- 内联数据事件载荷为 `type_len * 4` 字节，总占用为 `4 + type_len * 4`。
- 显式长度事件总占用为 `4 + array[0]`，其中 `array[0]` 包含其自身的 4 字节，
  实际数据从事件偏移 `+8` 开始，载荷为 `array[0] - 4` 字节。
- 变长 `PADDING` 总占用同样为 `4 + array[0]`；长度字之后到事件末尾必须全零。
  `time_delta == 0` 的 `PADDING` 一直填充到 `16 + commit_len`。
- `TIME_EXTEND` 和 `TIME_STAMP` 各占 8 字节，组合值使用
  `time_delta | (array[0] << 27)`。两者之后必须紧跟数据事件。

## 审计结果

`AuditResult` 同时返回页摘要、有效数据事件和全部错误定位信息。遇到首个结构性
错误后停止继续解析，避免在不可信长度或时钟状态下继续读取。`Finding` 中的
`global_offset` 可直接映射回输入字节流。

主要错误码包括：

- `PAGE_TAIL_SMUGGLING`
- `PADDING_SMUGGLING`
- `CONSECUTIVE_TIME_EXTEND`
- `ORPHAN_TIME_EXTEND`
- `ORPHAN_TIME_STAMP`
- `TIMESTAMP_REGRESSION`
- `TIMESTAMP_OVERFLOW`
- `CLOCK_JUMP_TOO_LARGE`
- `EXPLICIT_LENGTH_OVERFLOW`
- `UNKNOWN_EVENT_TYPE`
- `TRUNCATED_TRACE_ENTRY`
- `PAYLOAD_TOO_SMALL`

完整枚举及字符串名称见 `include/ftrace_audit/ftrace_audit.h` 与
`audit_error_name()`。
