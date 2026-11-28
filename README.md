# uringcore

可嵌入、零外部依赖的 C++17 `io_uring` 风格环形队列与链式异步调度核。
项目只依赖 C++17 标准库，默认以 `-Wall -Wextra -Wconversion -Werror`
构建。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

公共头文件为 `include/uringcore/ring.hpp`，静态库目标为
`uringcore::uringcore`。

## 基本用法

```cpp
#include "uringcore/ring.hpp"

using namespace uringcore;

ManualBackend backend;
Ring ring(RingConfig{}, &backend);
uint8_t storage[4096]{};
ring.register_buffers({FixedBuffer{storage, sizeof(storage)}});

SQE* read = ring.get_sqe();
read->opcode = IORING_OP_READ;
read->user_data = 1;
read->len = 512;
read->buf_index = 0;
read->flags = IOSQE_IO_LINK;

SQE* next = ring.get_sqe();
next->opcode = IORING_OP_NOP;
next->user_data = 2;

ring.submit();
backend.complete_user_data(1, 512);  // 模拟异步设备完成

while (const CQE* cqe = ring.peek_cqe()) {
    // cqe->user_data 是原始提交值
    // cqe->res 是完成结果
    ring.cqe_seen();
}
```

`ManualBackend` 用于确定性测试和受控集成。生产环境可实现
`uringcore::Backend`：

- `start()` 收到唯一 token、SQE 副本和已解析的固定缓冲区视图；允许同步
  调用完成回调。
- `cancel()` 必须停止操作且不得调用完成回调；返回 `true` 表示接受取消。
- 调度器是完成状态的唯一所有者，因此后端迟到的完成事件不会产生重复 CQE。

所有环操作和完成回调按单线程所有权设计；多线程后端需把回调串行化到环
所有者线程。

## 调度语义

### 软链与硬链

- `IOSQE_IO_LINK`：后继仅在前驱完成后启动。前驱返回负错误，或
  `READ`/`WRITE` 结果小于请求长度（短读/短写），立即把整个剩余链逐个
  完成为 `-ECANCELED`。
- `IOSQE_IO_HARDLINK`：后继仍在前驱完成后启动，但前驱错误或短读不阻断
  后继。前驱 SQE 的链路标志决定的是“到下一个 SQE”的边。
- 两种标志可逐边混用。一旦某条软边失败，剩余整条链都会取消；硬边只负责
  让它前面的失败不阻断后续。
- 链可以跨多次 `submit()` 延续：带链标志的最后一个 SQE 会等待下一次提交
  的第一个 SQE 成为其后继。若前驱已提前完成，后加入的后继会立即按前驱
  结果启动或取消。

### 全局屏障

`IOSQE_IO_DRAIN` 是双向屏障：

- 自身等待所有更早提交的 SQE 完成并已生成 CQE；
- 更晚提交的 SQE 也等待该 drain 完成，避免越过屏障。

CQE 是否已被用户消费不影响屏障；CQ 溢出列表中的完成同样算“已生成”。

### LINK_TIMEOUT

`IORING_OP_LINK_TIMEOUT` 必须直接链接在目标 SQE 之后，计时从目标开始执行
时启动（`SQE::timeout_ms` 为毫秒）：

- 目标在期限内完成：timeout 自身完成为 `-ECANCELED`，目标结果保持原值。
- 期限到达且目标未完成：目标被取消为 `-ECANCELED`，timeout 完成为
  `-ETIME`。目标节点先产生 CQE，随后 timeout 产生 CQE；timeout 的出边
  再按软链/硬链规则传播，软链后续级联取消。
- 一个 timeout 只影响其直接前驱；取消 timeout SQE 本身不会取消前驱。

### 固定缓冲区

`register_buffers()` 注册定长缓冲区表。`READ`/`WRITE` 的
`buf_index`、`buf_offset` 和 `len` 会被严格检查：

- 索引越界、`buf_offset > size`、或 `len > size - buf_offset` 都返回
  `-EFAULT`；
- 零长度访问允许 `buf_offset == size`；
- 注册项长度为非零但指针为空时注册返回 `-EINVAL`。

### 异步取消

`IORING_OP_ASYNC_CANCEL` 通过 `SQE::cancel_user_data` 按 `user_data`
定位目标（跳过取消请求自身），优先选择尚未完成的匹配项：

- 等待中目标：立即以 `-ECANCELED` 完成，取消请求返回 `0`；
- 在途目标：调用后端 `cancel()` 后以 `-ECANCELED` 完成，取消请求返回
  `0`；
- 目标已有完成记录：返回 `-EALREADY`；
- 找不到目标：返回 `-ENOENT`。

### 完成队列与溢出

- SQ/CQ 大小均必须是 2 的幂；头尾指针为 `uint32_t`，通过无符号自然回绕
  的差值判断空/满，通过 `index & (entries - 1)` 取槽位，不依赖取模比较。
- CQ 满时将新 CQE 追加到 FIFO overflow list，并置位
  `sq_flags() & IORING_SQ_CQ_OVERFLOW`。
- 每次 `cqe_seen()` 消费后自动按序搬入溢出项；`drain_overflow()` 也可显式
  排空。overflow 为空时自动清除标志。
- 每个成功进入调度器的 SQE 最终恰好产生一条 CQE；完成路径幂等，后端迟到
  回调、取消竞态和超时竞态都不会重复或丢失完成。

## 测试覆盖

`tests/ring_tests.cpp` 不使用第三方框架，覆盖：

- 软链短读级联 `-ECANCELED`、硬链遇错/短读继续、逐边混合链；
- `IO_DRAIN` 双向全局屏障与后继独立 SQE 阻塞；
- `LINK_TIMEOUT` 提前完成与超时双向竞态、硬链后续、软链级联；
- 固定缓冲区索引/偏移/长度边界；
- `ASYNC_CANCEL` 的等待中、在途、已完成、不存在四类结果；
- CQ 溢出标志、按序排空和消费后回填；
- 初始头尾位于 `UINT32_MAX` 附近的 SQ/CQ 回绕与满队列判定；
- 混合场景下每条 SQE 恰好一条原始 `user_data` CQE。
