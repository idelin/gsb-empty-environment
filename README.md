# QCOW2 v3 零依赖块存储后端

一个可嵌入的 C++17 QCOW2 v3 直接读写库，不依赖 QEMU、zlib 或其他外部运行时。库维护大端磁盘头、L1/L2 两级映射、两级 `COPIED` 标志、零簇标志、16 位 Refcount Table/Block，以及持久化内部快照表。

## 能力

- 严格编解码 104 字节 QCOW2 v3 头，支持 `cluster_bits = 9..21`、`refcount_order = 4`（16 位引用计数）。
- 校验 L1、Refcount Table、Snapshot Table 的簇对齐，所有关键加法、乘法和表范围均做 64 位溢出检查。
- 虚拟偏移跨簇读写；普通未分配簇回退到 raw 或 QCOW2 backing file。
- `QCOW_OFLAG_ZERO` 未分配簇直接返回零，并遮蔽 backing file。
- 部分写未分配簇时先物化旧内容；部分写已分配簇时按引用计数执行 COW，保留未覆盖字节。
- 内部快照：分配并复制快照 L1，递增全部可达 L2 表和数据簇引用计数，清除 L1/L2 的 `COPIED` 位。
- L1 或 L2 共享时先复制元数据簇；数据簇共享时复制原簇并递减旧引用计数。新簇引用计数为 1 时设置 `COPIED`。
- 引用计数归零立即可复用；跨越 Refcount Block 覆盖范围时自动分配并挂载新块，块自身引用计数为 1。
- `audit()` 统计镜像中每个物理簇的实际引用数，与全部 Refcount Block 条目严格逐簇比较，同时检查快照及元数据引用。

## 文件

- `include/qcow2.hpp`：公开 API 与格式常量。
- `include/qcow2.h`：兼容转发头。
- `src/qcow2.cpp`：静态库实现。
- `tests/qcow2_tests.cpp`：跨簇写、多代快照、零簇遮蔽、backing 链、Refcount 自举/复用、随机一致性和损坏审计测试。

## 构建

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

库和测试目标均以以下选项构建：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

可选 Sanitizer 构建：

```bash
cmake -S . -B build-asan -DQCOW2_ENABLE_SANITIZERS=ON
cmake --build build-asan
ASAN_OPTIONS=detect_leaks=0 ctest --test-dir build-asan --output-on-failure
```

安装后可通过 `qcow2::qcow2` CMake target 使用。

`CreateOptions::anticipated_snapshots` 控制 Refcount Table 的预留容量，默认按 16 代全盘改写估算；如果业务会创建更多代快照，可在创建镜像时调高。

## 示例

```cpp
#include <qcow2.hpp>

qcow2::CreateOptions options;
options.virtual_size = 64ULL * 1024ULL * 1024ULL;
options.cluster_bits = 16;
options.backing_file = "/images/base.qcow2";

auto image = qcow2::Image::create("/images/overlay.qcow2", options);

std::vector<uint8_t> page(4096, 0x5a);
image.write(8192, page.data(), page.size());

const qcow2::Snapshot snapshot = image.createSnapshot("before-upgrade");
image.write(8192, page.data(), page.size());

auto old_page = image.readSnapshot(snapshot, 8192, page.size());
image.verify();
```

`Image` 可移动、不可复制。打开时可设置 `read_only`，只读镜像拒绝写操作。修改后调用 `flush()` 或让对象析构即可落盘。

## 范围

实现聚焦于虚拟盘直接读写所需的核心 QCOW2 v3 结构，支持 16 位引用计数、内部磁盘快照和 backing 回退。压缩簇、加密、外部数据文件、位图扩展和 VM 内存状态快照不在范围内；打开包含未支持 incompatible feature 的镜像会明确报错。
