# WiscDB Value Log

一个零外部依赖、可导入的 C++17 键值分离（WiscKey 风格）存储库。小值直接内联在
键值索引中；超过阈值的大值顺序追加到固定容量 Vlog 分段文件。索引中的大值只保存
`(file_id, offset, length, seq_num)` 指针，并支持在线并发 GC 和稳定的只读快照。

代码按 `-std=c++17 -Wall -Wextra -Wconversion -Werror -Wpedantic` 构建。

## 特性

- 固定 32 字节记录头，包含 key、value、seq_num、flags 和 CRC32C。
- 固定容量 `.vlog` 分段，写满自动轮转；文件后缀和 20 位 file id 稳定可识别。
- CRC32C 全记录校验，打开时自动截断崩溃留下的不完整/损坏尾部。
- 小值内联、大值指针化；内存索引不复制大 value。
- 多线程并发 `Put/Get/Delete`、快照读取、前台或后台 GC。
- GC 按分段脏字节比例选择候选段，并顺序扫描记录。
- 搬迁必须通过索引锁内的条件 CAS；并发覆盖或删除会让 GC 放弃索引更新，避免旧值复活。
- 活跃快照共享可重定向 `RecordRef`，GC 搬迁时快照继续读取其逻辑版本。
- 已捕获但尚未完成的并发读也会被引用计数保护，段不会在读完成前被删除。
- GC 在删除前同步新 value 和元数据日志，并确认没有未完成的记录引用。
- append-only 元数据日志持久化内联值和指针；重启后恢复索引，不复制大 value。

## 快速使用

```cpp
#include <string>
#include "wiscdb/wiscdb.h"

wiscdb::StoreOptions options;
options.inline_threshold = 1024;       // <= 1 KiB 内联
options.segment_bytes = 16 * 1024 * 1024;
options.gc_min_dirty_percent = 50;

wiscdb::KVStore store("/data/example", options);
wiscdb::Status status = store.Open();
if (!status.ok()) {
  return 1;
}

status = store.Put("small-key", "inline-value");
status = store.Put("large-key", std::string(64 * 1024, 'V'));

std::string value;
status = store.Get("large-key", &value);

auto snapshot = store.CreateSnapshot();
store.Put("large-key", std::string(64 * 1024, 'W'));

std::string old_value;
snapshot->Get("large-key", &old_value);  // 仍读取 'V' 版本

wiscdb::GCStats stats = store.RunGC();   // 前台 GC
// store.StartBackgroundGC(std::chrono::milliseconds(500));
```

`Status::ok()`, `StatusCode`, `ToString()` 用于错误处理。`Get` 对不存在的 key 返回
`StatusCode::kNotFound`。

## 目录布局

```text
<store-dir>/
  00000000000000000001.vlog
  00000000000000000002.vlog
  ...
  index.log
```

`*.vlog` 是 Value Log 分段；`index.log` 是索引元数据日志。大值记录只在
`index.log` 中保存指针，不在日志中重复 value。

## 记录格式

所有整数使用 little-endian。

```text
Vlog record header (32 bytes)
  0   u32  magic       "VLG1"
  4   u16  version     1
  6   u16  flags       bit0 = relocated, bit1 = GC copy
  8   u32  key_len
  12  u32  value_len
  16  u64  seq_num
  24  u32  crc32c      CRC(header[0..24) || key || value)
  28  u32  reserved

payload: key bytes || value bytes
```

`Location.length` 是 value 字节数；`Location.offset` 指向记录头起始位置。

`index.log` 使用独立的 32 字节头和 CRC32C，记录 `PutInline`、`PutLarge`、
`Delete`、`Relocate` 四类操作。大值操作的 payload 只有 24 字节 Location 元数据。
恢复时按 `seq_num` 应用日志，较新的覆盖/删除不会被旧搬迁记录覆盖。

## GC 一致性

1. 候选段必须已封存、不是 active segment，且 `dead_bytes / total_bytes` 达到
   `gc_min_dirty_percent`；`RunGC(true)` 可强制扫描所有封存段。
2. GC 顺序扫描候选段的每条记录。若记录既不是当前索引版本，也没有任何活跃快照
   引用，则视为死记录，不搬迁。
3. 存活记录写入新的 active 段后，GC 在索引写锁内按
   `(file_id, offset, length, seq_num)` 条件比较并重定向引用。若该 key 已被并发
   `Put`/`Delete` 覆盖，索引不会被写回旧值。
4. 快照与当前索引共享稳定的 `RecordRef`。GC 原子地把它的 Location 重定向到新副本，
   因此旧快照在旧段删除后仍可读。
5. 删除段之前同步新 value 和 `index.log`，检查当前索引、所有活跃快照和已捕获读引用；
   全部为零后才 unlink 旧文件。

因此不会出现“GC 把旧版本写回当前索引”的复活问题，也不会在并发读尚未完成时删除其
所在段。

## 崩溃恢复

- Vlog 打开时逐条校验 magic、长度、CRC32C；最后一条不完整或校验失败的记录会被截断，
  前面完整记录保留。
- 元数据日志同样会截断不完整的尾部记录。
- 恢复时只接受仍能在 Vlog 中定位且 key/seq 匹配的当前大值指针。若最新大值记录被截断，
  该 key 被丢弃，不会回退到更旧版本。
- GC 在物理删除旧段前强制同步新副本和搬迁元数据，避免重启后索引指向已删除文件。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

或直接把库作为子目录导入：

```cmake
add_subdirectory(path/to/wiscdb)
target_link_libraries(your_app PRIVATE wiscdb)
```

安装后也可以使用 `find_package(wiscdb CONFIG REQUIRED)`，目标名为
`wiscdb::wiscdb`。

测试覆盖：

- CRC32C 标准向量与分段增量计算。
- Vlog 分段轮转、扫描、读取、删除和重启恢复。
- 崩溃截断时只保留完整前缀。
- 小值内联、大值指针和重启恢复。
- 覆盖/删除下快照可读性及在线 GC。
- 旧版本绝不回写当前索引的多线程读写 + GC 压测。
- GC 后磁盘字节精确回收和搬迁元数据重启持久性。
- 前台与后台 GC。

## 平台说明

实现使用 POSIX `pread/pwrite/fdatasync/ftruncate/unlink`，目标为 Linux/macOS 类系统；
不依赖任何第三方库。`ValueLog` 是低层分段存储 API，`KVStore` 是完整的键值分离引擎。
