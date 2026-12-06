# GPADL Ring Guard

基于 C++20 标准库实现的 VMBus GPADL 重组、PFN 隔离和环形缓冲安全读取库，供 Hyper-V 通道管理层或虚拟设备驱动嵌入。库不依赖第三方代码，也不直接绑定操作系统映射 API；`IPageSource` 是驱动接入真实 PFN 映射的移植边界。

## 目录

- `include/gpadl_ring/gpadl_ring.hpp`：公共接口、线格式常量、策略、注册表和环形缓冲 API。
- `src/gpadl_ring.cpp`：小端解码、分片重组、安全校验、PFN 归属、跨页访问和环形缓冲实现。
- `tests/test_gpadl_ring.cpp`：零依赖自动化测试套件。
- `CMakeLists.txt`：C++20 静态库与 CTest 目标。

## 线协议兼容

库支持两种显式方言，避免把任务中的精简结构与上游 VMBus 控制消息混淆：

- `WireDialect::VmbusMessage`：解析 Linux/Hyper-V 风格完整消息。
  - `vmbus_channel_gpadl_header` 含 8 字节 `vmbus_channel_message_header`、`child_relid`、`gpadl`、`range_buflen`、`rangecount` 和变长 `gpa_range`。
  - `vmbus_channel_gpadl_body` 含消息头、`msgnumber` 分片序号、`gpadl` 和 64 位 PFN 数组。
  - 首包消息类型为 `6`，续包消息类型为 `7`。
- `WireDialect::Compact`：解析题目描述的精简小端布局。
  - Header 固定部分依次为 `child_relid:u32`、`gpadl:u32`、`range_buflen:u16`、`rangecount:u16`。
  - Body 固定部分依次为 `sequence:u32`、`gpadl:u32`，后接 PFN 数组。

每个 `gpa_range` 的线格式为 `byte_count:u32`、`byte_offset:u32`、`gpa_page:u64[]`。期望 PFN 数按 `ceil((byte_offset + byte_count) / 4096)` 计算，并使用 64 位运算检查溢出。

## 隔离保证

- 重组时校验固定头长度、`range_buflen` 边界、尾字节、范围数、`byte_offset < 4096`、PFN 总数和分片序号。
- 拒绝重复 `(child_relid, gpadl)`、同一句柄跨 `child_relid` 使用、续包来源子分区不匹配、序号跳跃/重复和超出剩余 PFN 数的分片。
- `SecurityPolicy` 可配置受保护宿主机 PFN 区间、最大范围数、最大映射字节数、最大 PFN 数和单包长度。
- `GpadlRegistry` 维护 PFN 到已提交分区/句柄的归属；提交前拦截受保护 PFN 和其他子分区重叠页。
- `RingView` 对共享头部只做一次 12 字节快照；`RingReader` 使用可信消费游标，校验索引范围、8 字节对齐、环绕距离、帧步长和单包上限，载荷复制到私有 `std::vector<std::byte>` 后才推进并发布 `read_index`。
- `RingWriter` 同样快照索引并检查环形空闲距离，防止驱动侧写入越界。
- `ChannelManager`/`GpadlRegistry::teardown_gpadl` 在 `OPENED` 状态拒绝拆链；非 `CLOSED` 状态拒绝回收；页引用非零时返回 `PageReferencesBusy`。只有通道关闭且引用归零后才删除描述符和 PFN 归属。

## 构建与测试

要求支持 C++20 的 Clang 或 GCC，以及 CMake 3.16+。

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以直接编译测试：

```sh
clang++ -std=c++20 -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion \
  -Iinclude tests/test_gpadl_ring.cpp src/gpadl_ring.cpp \
  -o "$TMPDIR/gpadl_ring_test"
"$TMPDIR/gpadl_ring_test"
```

在缺少有效 `xcode-select` 开发者目录的 macOS 环境中，CMake 会优先使用编译器真实路径同目录下的 `ar` 和 `ranlib`；也可显式传入：

```sh
cmake -S . -B build \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

## 驱动接入要点

1. 用平台策略填充 `SecurityPolicy::protected_pfns`，创建 `GpadlRegistry` 或 `ChannelManager`。
2. 收到首包时调用 `submit_header(packet, dialect)`；若未完整，继续按顺序调用 `submit_body(packet, dialect, source_child_relid)`。
3. 重组完成后从 `find_committed()` 取得描述符，并由驱动实现 `IPageSource`，把每个 PFN 映射到可访问的 4 KiB 页。
4. 用描述符、页源和 `RingLayout` 构造 `RingBinding`/`RingView`；通过 `RingReader::open()` 和 `read_message()` 消费报文，或通过 `RingWriter` 发送响应。
5. 环形绑定持有页引用时调用 `retain_page_reference()`；绑定销毁后调用 `release_page_reference()`。通道进入 `Closed` 且引用归零后调用 `teardown_gpadl()`。

## 测试覆盖

测试套件当前包含 147 项检查，覆盖：

- Compact 与完整 VMBus 两种方言的多片 GPADL 重组。
- 多 PFN 分片、序号续包、完整描述符提交和跨页环形合法收发。
- 普通小包、跨 4096 字节数据区环绕的报文读写，以及双向两个独立环形绑定。
- `range_buflen` 下溢、超大 `byte_count/byte_offset` 几何溢出、续包 PFN 超长和序号缺口。
- 受保护 PFN、跨分区 PFN 重叠、重复句柄、跨 `child_relid` 句柄盗用和续包来源伪造。
- 越界索引、未对齐索引、生产者边界篡改、包长超限和环绕帧越界。
- 读取后共享 `read_index` 被重置导致的双读/重放检测。
- `OPENED` 状态过早拆链、`CLOSING` 拒绝、页引用未归零和关闭后正常回收。

测试已在 Apple Clang 21（C++20）下通过普通构建、CTest、严格警告编译以及 AddressSanitizer/UBSan 运行。
