# SPC-4 SCSI-3 Persistent Reservations 引擎

面向块存储目标端（SAN / iSCSI Target / FCoE Target）的可嵌入、零外部依赖
C++17 持久预留（Persistent Reservations，PR）状态机。实现 SPC-4（rev 37）
第 5.8 节定义的全部六种预留类型、完整 PR-OUT / PR-IN 服务动作、读写访问
矩阵、抢占（fence）语义与 32 位 `PRgeneration` 记账规则，用于防止 HA 集群
脑裂节点向共享 LUN 双主写穿。

## 目录结构

- `include/scsi/pr.h`：公共 API、数据结构与 SCSI 线格式编解码声明。
- `src/pr.cpp`：线程安全的状态机实现，编译为静态库 `libscsi_pr.a`。
- `tests/test_pr.cpp`：零依赖单元测试（自带轻量断言框架）。
- `examples/target_flow.cpp`：目标端注册、预留、抢占、访问判定示例。
- `CMakeLists.txt` / `Makefile`：两种等价构建入口。

## 构建与测试

要求编译器支持 C++17，无任何第三方依赖。

```bash
# 方式一：Make（严格告警，告警即错误）
make test

# 方式二：CMake / CTest
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

库与测试均以下列选项零告警编译通过（GCC 15 验证）：

```
-std=c++17 -Wall -Wextra -Wconversion -Wsign-conversion -Wpedantic -Wshadow -Werror
```

## 核心 API

每个逻辑单元（LUN）持有一个 `scsi_pr::PersistentReservation` 实例，所有
方法内部加锁，可由目标端的 per-nexus 命令线程并发调用：

- `pr_out(nexus, request)`：执行 PR-OUT 七个服务动作。
- `read_keys` / `read_reservation` / `read_full_status`：PR-IN 快照。
- `check_access(nexus, READ|WRITE)`：在派发 READ/WRITE 命令前做矩阵判定，
  返回 `SUCCESS` 或 `RESERVATION_CONFLICT`。
- `task_begin` / `task_end` / `task_aborted` / `take_aborted_tasks`：在途
  任务登记与 `PREEMPT AND ABORT` 的 TASK ABORTED 终止清单。

`PrStatus` 到 SCSI 的映射由 `to_scsi_status` / `to_sense_key` /
`to_additional_sense_code` 提供：

| PrStatus | SCSI status | Sense key | ASC/ASCQ |
| --- | --- | --- | --- |
| `SUCCESS` | `00h` GOOD | `00h` | `0000h` |
| `RESERVATION_CONFLICT` | `18h` RESERVATION CONFLICT | 无 sense | `0000h` |
| `ILLEGAL_REQUEST` | `05h` ILLEGAL REQUEST | `05h` | `2600h` |

CDB 与参数块的线格式助手包括 `build_pr_out_cdb` / `parse_pr_out_cdb`、
`build_pr_in_cdb` / `parse_pr_in_cdb`、`decode_pr_out_parameter` 以及
`encode_read_keys` / `encode_read_reservation` / `encode_read_full_status`，
全部按大端编解码。PR-OUT 类型字段位于 CDB byte 14 的低 5 位，服务动作位于
byte 7。

## 读写访问矩阵（SPC-4 Table 47）

三类主体：Holder（单持有者类型的预留持有者）、Registrant（其他已注册
I_T nexus）、Unregistered（未注册发起端）。`All Registrants` 类型中每个
注册者都是共同持有者。

| 类型 | 值 | Holder R/W | 其他 Registrant R/W | Unregistered R/W |
| --- | --- | --- | --- | --- |
| Write Exclusive | `1h` | 允许 / 允许 | 允许 / 拒绝 | 允许 / 拒绝 |
| Exclusive Access | `3h` | 允许 / 允许 | 拒绝 / 拒绝 | 拒绝 / 拒绝 |
| Write Exclusive - Registrants Only | `5h` | 允许 / 允许 | 允许 / 允许 | 允许 / 拒绝 |
| Exclusive Access - Registrants Only | `6h` | 允许 / 允许 | 允许 / 允许 | 拒绝 / 拒绝 |
| Write Exclusive - All Registrants | `7h` | 共同持有者，允许 / 允许 | 同左 | 拒绝 / 拒绝 |
| Exclusive Access - All Registrants | `8h` | 共同持有者，允许 / 允许 | 同左 | 拒绝 / 拒绝 |

无预留时任意 nexus 的 READ/WRITE 均放行。已废弃的 `2h`/`4h` 类型返回
`ILLEGAL_REQUEST`。

## 关键状态机语义

### REGISTER / REGISTER AND IGNORE EXISTING KEY

- 未注册 nexus：必须 `SARK != 0`，否则 `ILLEGAL_REQUEST`；普通 `REGISTER`
  还要求 `RK = 0`，否则冲突。
- 已注册 nexus 改键：普通 `REGISTER` 必须携带与当前键匹配的 `RK`；
  `REGISTER AND IGNORE EXISTING KEY` 跳过该校验，但仍拒绝重复键与
  `SARK = 0` 的未注册注册。
- 已注册 nexus 传 `SARK = 0` 即注销：普通 `REGISTER` 校验 `RK` 匹配，
  IGNORE 变体可直接注销。
- 单持有者预留（`1h/3h/5h/6h`）的持有者注销时自动释放预留；
  `All Registrants`（`7h/8h`）下只有最后一名注册者注销才释放。
- 任意 LUN 上的 64 位预留键必须唯一，重复键返回 `RESERVATION_CONFLICT`。

### RESERVE / RELEASE / CLEAR

- 仅已注册 nexus 可 `RESERVE`；已存在单持有者预留时只有持有者可改类型，
  已存在 `All Registrants` 预留时只能再请求 AR 类型。
- `RELEASE` 不删除注册项；AR 预留可由任意注册者释放。
- `CLEAR` 清空注册表与预留，仅注册者可调用。

### PREEMPT / PREEMPT AND ABORT

- 仅注册者可调用；`SARK != 0` 时移除所有键匹配 `SARK` 的其他注册者，
  匹配自身或无匹配均返回冲突。
- 被移除者包含单持有者预留的持有者时，预留所有权与类型原子切换给抢占者。
- `SARK = 0` 仅在 `All Registrants` 预留下合法，踢除抢占者之外的全部
  注册者，AR 预留随存活注册者保留；在非 AR 预留下返回冲突。
- `PREEMPT AND ABORT` 额外把被踢 nexus 的全部在途任务移入 TASK ABORTED
  清单（`take_aborted_tasks`），普通 `PREEMPT` 不终止在途任务。

### PRgeneration（32 位）

仅在成功修改注册表的动作后递增一次：`REGISTER` /
`REGISTER AND IGNORE EXISTING KEY`（注册、改键、注销）、`PREEMPT` /
`PREEMPT AND ABORT`、`CLEAR`。`RESERVE`、`RELEASE`、PR-IN 以及任何失败
操作都不递增；计数器为 `uint32_t`，在 `2^32` 处自然回绕。

## 测试覆盖

`tests/test_pr.cpp` 共 271 项断言，覆盖：

- 6 种类型 × 3 类主体 × READ/WRITE 的完整 36 格权限矩阵。
- REGISTER / REGISTER_IGNORE 状态机、键匹配、重复键、注销自动释放。
- All Registrants 共同持有、末员注销释放、AR 释放与类型转换。
- PREEMPT 持有者原子切换、SARK=0 全踢、PREEMPT AND ABORT 任务终止。
- PRgeneration 在成功/失败/RESERVE/RELEASE/CLEAR 下的精确记账。
- PR-IN 快照与 READ KEYS / READ RESERVATION / READ FULL STATUS 线格式、
  CDB 与 24 字节 PR-OUT 参数块编解码、SCSI 状态/sense 映射。

## 嵌入说明

状态保存在易失内存中；`APTPL` 位被接受并记录在请求结构中，跨上电持久化
由嵌入目标端负责。传输标识（initiator/target port）由目标端映射为
`ITNexusId`，状态机本身不绑定 FC / iSCSI / SAS 传输。
