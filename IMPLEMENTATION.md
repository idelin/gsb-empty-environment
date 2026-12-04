# dm-writecache 风格持久化写缓存引擎

本目录提供一个零第三方依赖的 C++17 块设备写缓存库。它在慢速主盘与低延迟缓存介质之间维护 512 字节扇区版本、单调序列号、FLUSH 纪元和严格顺序回写，并包含断电恢复与随机混沌测试。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j2
ctest --test-dir build --output-on-failure
./build/writecache_example

# 更强的随机断电前缀测试（默认 64 个种子，压力运行可提高到 512）
WC_CHAOS_SEEDS=512 ./build/writecache_tests
```

所有库和测试目标均使用 `-std=c++17 -Wall -Wextra -Wconversion -Wsign-conversion -Werror -Wpedantic`。

## 目录结构

- `include/writecache/writecache.hpp`：公共 API、配置、统计、主盘/缓存介质接口和引擎声明。
- `src/writecache_engine.cpp`：映射、序列号、纪元屏障、水位、回写调度、槽位释放和恢复重建。
- `src/cache_format.hpp`：固定槽位帧、CRC32、小端序列化和缓存头格式。
- `src/devices.cpp`：内存主盘/缓存介质，以及 Linux POSIX `pread/pwrite/fsync` 文件实现。
- `tests/writecache_tests.cpp`：确定性场景、故障注入和随机断电前缀 property test。
- `examples/basic_usage.cpp`：最小嵌入用法。

## 嵌入方式

库不绑定具体块设备或文件系统。嵌入块设备层时实现：

- `writecache::IBlockDevice`：主盘扇区读、写和 `flush`。
- `writecache::ICacheMedia`：持久缓存字节区读、写和 `flush`。

然后构造 `writecache::WriteCacheEngine` 并调用 `initialize()`。主机写路径按扇区调用 `write(lba, data, sector_count, options)`；普通 `FLUSH` 调用 `flush()`；仅需要记录屏障纪元但由外部调度器回写时可调用 `recordFlushBarrier()` 和 `writeback()`。

随库提供的 `makeMemoryBlockDevice`、`makeMemoryCacheMedia` 用于测试或内存模拟；`makeFileBlockDevice`、`makeFileCacheMedia` 提供真实文件 backed 持久化。

## 关键不变量

### 序列号与最新版本

- 每次分配一个扇区版本时分配全局单调递增 `seq_count`。
- 每个槽位帧记录 `(original_sector/lba, seq_count, epoch, state, data_crc, header_crc)` 和 512 字节数据。
- 同一 LBA 多次覆盖会写入新的版本记录；旧版本被标记为 `Obsolete` 并持久化作废状态。
- 读路径始终选择 `latest_map_[lba]`，即恢复时按 `seq_count` 升序扫描后最后写入的有效版本；未命中则穿透主盘。

### FLUSH 纪元与顺序回写

- 引擎初始纪元为 `1`。收到 FLUSH 时，当前所有活动映射被标记为 `Committed`，随后纪元递增并持久化缓存头。
- 严格模式下，回写候选按 `(epoch asc, LBA asc, seq asc, slot index)` 排序。
- 调度器一次处理一个最旧纪元组；组内按主盘 LBA 升序写入。该组全部扇区写入成功并完成主盘 `flush()` 后，才把槽位帧写成 `Free`、删除映射并复用槽位。
- 只有最旧低纪元组完整落盘并完成主盘 Flush 后，调度器才会处理更高纪元。因此高纪元块不可能越过尚未完成屏障的低纪元组。
- `writeback(max_slots)` 的预算也不会跨越纪元边界：预算在最旧纪元组内耗尽时，不会写入下一纪元。
- `FUA` 写在缓存持久化后执行一次完整有序 drain，保证该 FUA 写及之前的活动版本按序落盘。

### 水位与缓存满

- `high_watermark` 和 `low_watermark` 按活动映射扇区数配置，且 `0 < low <= high <= slot_count`。
- 写后活动映射数达到高水位时，循环回写直到映射数不高于低水位。
- 所有物理槽位均为活动最新版本且没有 Free/Obsolete 可分配时，写路径同步执行一次有序回写释放槽位，然后重试分配；这就是缓存满时的阻塞背压。
- 槽位释放严格发生在对应主盘写成功和主盘 Flush 成功之后。

### 断电恢复

缓存帧采用固定大小和双重 CRC：

- 缓存头和槽位头有头 CRC。
- 扇区数据有数据 CRC。
- 全零槽位视为从未使用。
- CRC/魔术字/长度校验失败的帧视为未完整落盘的半截写入并丢弃。
- `Free` 和已持久化 `Obsolete` 帧不参与映射。
- 其余有效帧按 `seq_count` 升序重建 `LBA -> slot`，高序列号覆盖低序列号；同一 LBA 的多余活动旧帧在内存中标记作废。

随机测试中的 `TornCacheMedia` 会在指定的低层 `writeBytes` 调用中只写入一个非完整前缀，模拟任意时刻掉电造成的半帧。恢复后，测试把 16 个 LBA 的实际视图与整个写入意图序列的某个合法前缀重放结果比较；最终阶段再执行全量写入、FLUSH 和主盘逐扇区比对，验证最终一致性。

## 测试覆盖

- 100 次高频同扇区覆写，校验序列号递增、最新数据和旧版本计数。
- 随机 LBA 多纪元写入，录制主盘写/Flush 事件，断言纪元优先于纯 LBA 排序。
- `writeback(1)` 预算和跨纪元屏障边界。
- 高低水位触发、回写到低水位、8 槽缓存满后同步回收释放。
- 5 轮 FLUSH，每轮 4 个 LBA，校验每轮 LBA 顺序、Flush 次数、纪元递增和读回。
- FUA 触发有序 drain。
- 注入半截槽位帧，验证 CRC 丢弃和旧版本保留。
- 销毁并重建引擎，验证按 `seq_count` 升序重建映射。
- 文件设备 + 文件缓存的真实 reopen 持久化测试。
- 64 个默认随机种子（压力命令可跑 512 个）的随机掉电恢复与合法前缀验证，以及最终主盘一致性比对。

当前默认 `ctest` 中的随机套件执行 64 个种子；`WC_CHAOS_SEEDS=512` 压力轮次已验证 60,107 项检查全部通过。
