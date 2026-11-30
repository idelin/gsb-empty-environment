# ZNS Controller Model

嵌入式 NVMe Zoned Namespace（ZNS）控制器模型，面向块存储控制器固件与
仿真器。零外部依赖，仅使用 C++17 标准库；所有命令在内部互斥锁下串行
提交，可被多个主机命令线程并发调用，状态转移与配额计数具备原子性。

## 组件

- `include/zns/zns.hpp` — 公共 API：7 态枚举、完成状态码、`ZoneConfig`
  （几何）、`ControllerConfig`（MAR/MOR/ZASL）、`ZoneInfo` 快照与
  `ZnsController` 命令接口。
- `src/zns.cpp` — 静态库实现（状态机、配额计数、隐式驱逐、ZRWA 位图）。
- `tests/test_zns.cpp` — 自包含单元测试（无第三方测试框架）。
- `examples/demo.cpp` — 典型用法演示。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/zns_demo
```

库与测试均以
`-std=c++17 -Wall -Wextra -Wconversion -Wsign-conversion -Wpedantic -Werror`
编译，零告警。

## 语义摘要

### 状态机与容量

- 完整 7 态：`EMPTY`、`IMPLICITLY_OPENED`、`EXPLICITLY_OPENED`、
  `CLOSED`、`FULL`、`READ_ONLY`、`OFFLINE`。
- 每个分区独立保存 `ZSZE`（地址跨度）与 `ZCAP`（可写容量）。
  `[SLBA + ZCAP, SLBA + ZSZE)` 区间可寻址但永不可写；任何使写指针越过
  `SLBA + ZCAP` 的写/追加均以 `BOUNDARY_ERROR` 原子拒绝，写指针不变。
- 顺序写要求 `SLBA == WP`，否则返回 `UNALIGNED_WRITE`；写指针严格单调
  递增，写满 `ZCAP` 自动进入 `FULL` 并释放 Open/Active 配额。

### MAR/MOR 双配额

- `IMPLICITLY_OPENED` 与 `EXPLICITLY_OPENED` 同时计入 Open 与 Active；
  `CLOSED` 仅计入 Active；`EMPTY`/`FULL`/`READ_ONLY`/`OFFLINE` 不计。
- 配额字段为 0 表示不受限（与 Identify 字段约定一致）。
- 隐式打开（顺序写、Zone Append、启用 ZRWA）遇 MOR 已满时，仅自动关闭
  一个无活动 ZRWA 的 `IMPLICITLY_OPENED` 分区（确定性首匹配）；不存在
  合格隐式分区时立即返回 `TOO_MANY_OPEN_ZONES`，绝不关闭
  `EXPLICITLY_OPENED` 分区。
- 从 `EMPTY` 隐式打开还需 Active 名额，MAR 已满返回
  `TOO_MANY_ACTIVE_ZONES`；从 `CLOSED` 打开不新增 Active 计数。

### Zone Append

- 入参为分区起始 `SLBA` 与长度；长度超 `ZASL` 返回 `APPEND_TOO_LARGE`，
  跨 `ZCAP` 返回 `BOUNDARY_ERROR`，均不推进写指针。
- 控制器在临界区内原子分配实际起始 LBA（当前 WP）并经 `actual_lba`
  返回，随后推进 WP；满 `ZCAP` 转 `FULL` 并释放双配额。

### 管理命令与 ZRWA

- `resetZone` 将可重置分区恢复 `EMPTY` 与初始 WP；`resetAllZones`
  （SelectAll 语义）跳过 `READ_ONLY`/`OFFLINE`，返回重置数量。
- `finishZone` 直接将 WP 推到 `SLBA + ZCAP` 并转 `FULL`。
- `setReadOnly`/`setOffline` 为错误注入管理接口，均释放双配额并终止
  ZRWA。
- ZRWA 窗口在启用时固定于当前 WP、长度不可越过剩余 `ZCAP`；
  `writeZrwa` 仅允许窗口内随机覆写，不推进 WP；`flushZrwa` 把 WP 推进到
  最高脏块之后（单调不回退），恰好写满 `ZCAP` 时转 `FULL` 并终止窗口；
  活动 ZRWA 期间拒绝 Close/Finish/驱逐，Reset 或进入终态会终止窗口。

## 测试覆盖

242 项断言，覆盖：7 态转移与非法转移、`ZCAP`/`ZSZE` 边界、MOR 临界
隐式驱逐与 MAR 耗尽原子拒绝、显式分区保护、Zone Append 超 `ZASL`/跨
`ZCAP`/原子 LBA 分配、SelectAll 重置与 Finish、ZRWA 窗口越界、刷盘
推进边界与单调性，以及 8 线程并发追加的无丢失/无越界验证（TSan/ASan/
UBSan 干净）。
