# perf.data 离线安全审计库

面向云主机性能剖析与内核安全监控平台的 C++17 静态库。它只读取内存中的
`perf.data`（`PERFILE2`）字节，不写文件、不依赖第三方库，用于在解析不可信租户
节点回传数据之前执行有界、严格的安全审计。

## 审计内容

- `perf_file_header`：检查小端 `PERFILE2` 魔数、104 字节头长度、
  `attr_size >= 16`、`attrs`/`data`/`event_types` 描述符与 256 位
  `adds_features` 位图。
- 物理布局：所有非空主节区、Feature Section 描述符表、以及每个置位 bit 对应的
  Feature Section 都必须不覆盖文件头、无 `offset + size` 64 位回绕、不越过文件
  尾，并且两两物理区间不重叠。
- `attrs`：按 `attr_size + 16` 的步长遍历属性记录，检查 `perf_event_attr.size`
  不超过头部 `attr_size`，检查 ID 映射表边界和 8 字节对齐，并拒绝重复
  `sample_id`。
- `data`：从 `data.offset` 到 `data.offset + data.size` 顺序解析每条
  `perf_event_header`。`size < 8`（包括零长度死循环）、非 8 字节对齐、跨越
  `data` 边界都会立即失败。
- `PERF_RECORD_MMAP` / `PERF_RECORD_MMAP2`：检查固定字段边界、`addr + len`
  64 位回绕、路径在记录负载内 NUL 终止且不含控制字符。MMAP2 的匿名
  `PROT_WRITE|PROT_EXEC` 映射会记录为告警。
- `PERF_RECORD_COMM` / `PERF_RECORD_FORK`：检查定长字段边界；COMM 名称必须
  在去掉 `sample_id_all` 尾部后仍以 NUL 终止。
- `sample_id_all`：按首个启用该选项的属性的 `sample_type` 解析尾部布局，
  校验尾部不被截断；存在 `PERF_SAMPLE_TIME` 时要求时间戳不倒退。

W+X 匿名映射和 ID 映射表与其他节区的物理重叠属于告警，不会让 `ok()` 变为
`false`；其余检查均为致命错误，审计在首个致命错误处停止。`PERF_RECORD_SAMPLE`
本身只做头部边界检查，不解析其内部 sample 字段。

## API

```cpp
#include "perf_data_audit.h"

std::vector<uint8_t> bytes = load_untrusted_perf_data();
perf_audit::AuditReport report = perf_audit::audit(bytes);
if (!report.ok()) {
    const perf_audit::AuditIssue* issue = report.first_error();
    // issue->code, issue->offset, issue->detail
}
for (const perf_audit::EventRecord& event : report.events) {
    if (event.mmap && event.mmap->writable_executable &&
        event.mmap->anonymous) {
        // 可疑匿名 W+X 映射
    }
}
```

主要公开类型：`PerfFileHeader`、`AttrRecord`、`FeatureSection`、
`EventRecord`、`MmapRecord`、`CommRecord`、`ForkRecord`、`AuditIssue`、
`AuditReport`、`ErrorCode`。输入缓冲区在 `audit()` 返回后即可释放。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库与测试均使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。也可关闭
测试构建：`-DPERF_DATA_AUDIT_BUILD_TESTS=OFF`。

测试覆盖：合法全量文件解析、零长度/越界/未对齐事件、截断事件头、
`attrs`/`data`/Feature/描述符表重叠、64 位回绕、非法属性尺寸、重复
`sample_id`、ID 表越界/非对齐、MMAP2 地址回绕、W+X 匿名映射告警、
COMM 缺失 NUL、路径控制字符、时间戳倒退与 `sample_id` 尾部截断。
