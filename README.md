块存储完整性保护子系统需嵌入一个零外部依赖的 C++17 模块，对 Linux dm-integrity 风格的超级块、环形日志分区（Journal Section）与数据扇区标签执行崩溃恢复与防重放校验。超级块包含 8 字节魔数 "integrt\0"、版本号、provided_data_sectors、tag_size、journal_sections 与 recalc_sector 游标；每个日志分区由固定数量的日志扇区组成，扇区尾部存储单调递增的 commit_id，日志条目记录目标逻辑扇区号及对应的完整元数据标签。崩溃恢复阶段，引擎扫描全部日志分区，识别各分区的有效 commit_id 序列并找出最大连续提交链：若某分区内不同日志扇区的 commit_id 不一致（模拟断电撕裂写），或分区头部校验失败，则整段丢弃该未闭合分区；对于已提交链路，仅按最新提交序重放且严格丢弃旧 commit_id 残留条目以阻止历史标签回滚重放。正常读取数据扇区时，结合注入的标签计算回调核对数据与标签一致性，拦截长度错配、越界扇区号与单比特篡改。提供单元测试验证撕裂写恢复、旧日志重放阻断与在线标签校验。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

## 模块结构

- `include/integrity/integrity.hpp` — 公开 API：`Superblock` 编解码、日志扇区编解码、`recover_journal` 崩溃恢复、`IntegrityEngine` 在线校验。
- `src/integrity.cpp` — 实现（CRC32、小端序列化、提交链恢复、防回滚）。
- `tests/test_integrity.cpp` — 零依赖单元测试（撕裂写丢弃、头部损坏丢弃、旧 commit_id 重放阻断、在线标签校验、回滚拒绝）。
