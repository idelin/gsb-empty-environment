# 写缓存引擎实现

完整设计、API、恢复协议和测试说明见 [`IMPLEMENTATION.md`](IMPLEMENTATION.md)。

快速验证：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j2
ctest --test-dir build --output-on-failure
./build/writecache_example
```

以下为任务原始需求：

---

混合存储系统（Linux `dm-writecache` 架构）在慢速磁盘前叠加一块低延迟持久化内存/NVMe 写缓存，将随机小写合并为顺序回写，同时必须严格遵守应用发出的 `FLUSH` / `FUA` 写入屏障顺序（绝不允许屏障后的新写入比屏障前的旧写入更早落入主盘），否则崩溃后文件系统日志一致性将被彻底破坏。请用 C++17 实现可嵌入块设备层的持久化写缓存引擎库（零外部库依赖，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警）。核心实现须覆盖：1）元数据槽位与单调序列号 `seq_count`：每个缓存块记录 `(original_sector, seq_count)`，同一逻辑扇区多次覆盖写时分配新序列号，读路径始终返回该扇区最大 `seq_count` 的有效缓存块（未命中则穿透主盘）；2）写屏障纪元管理：每当收到 `FLUSH` 时递增提交纪元，将之前全部脏块标记为已提交；支持按主盘 LBA 升序批量排序回写（Writeback），但回写调度必须严格遵守纪元约束——当开启严格顺序模式时，同一逻辑扇区旧版本在被新版本覆盖后直接作废，且高纪元块不得越过尚未刷盘的低纪元屏障先行落盘；3）高低水位触发回写与缓存满阻塞释放：仅当某脏块成功写入主盘并完成主盘 Flush 后才可释放该缓存槽位；4）模拟任意时刻断电恢复：扫描缓存区全部元数据槽位，丢弃未完整落盘的半截写入，按 `seq_count` 升序重建映射表，确保崩溃后读取到的磁盘视图严格等于某个合法前缀状态。测试须覆盖高频同扇区覆写、多轮 `FLUSH` 屏障、随机时刻模拟断电恢复与主盘最终一致性验证。
