云存储虚拟化后端（SPDK/vDPA 存储控制器）在将租户虚拟机提交的 NVMe I/O Submission Queue Entry（SQE）下发至物理 NVMe 盘或远程 NVMe-oF 目标前，需要一套可嵌入存储数据面的纯 C++17 核验组件（零外部依赖，按 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译），直接解析原始 64 字节 SQE、PRP 列表与 16 字节 SGL 描述符，阻断跨租户 LBA 越界读写、Admin 命令走私与 DMA 物理页逃逸。组件须实现：1）严格解析 64 字节 NVMe SQE（`CDW0` 含 `OPC`/`FUSE`/`PSDT`、`NSID`、`DPTR` 的 PRP1/PRP2 或 SGL1、`CDW10–CDW15`），拦截 I/O 队列中混入特权 Admin/危险操作码（如 Format NVM `0x80`、Sanitize `0x84`、Firmware Commit `0x10` 或未在租户策略白名单内的 Vendor Specific Opcode）以及访问非本租户授权的 `NSID`；2）对读写/对比/写零命令精确计算逻辑块范围 `[SLBA, SLBA + NLB + 1)`（注意 NVMe `NLB` 为 0-based），执行无符号 64 位溢出保护并强制校验全部访问块严格落入当前租户在该 `NSID` 下获批的 LBA 分区区间，阻断利用 `SLBA = UINT64_MAX` 回绕绕过上界检查的越界读写；3）完整核验数据传输描述符 `DPTR`：当 `PSDT=0b00`（PRP）时，校验传输总字节数 `(NLB + 1) * block_size` 与 PRP1（允许页内偏移）+ PRP2/PRP List 精确匹配、PRP List 链式下一页指针必须 4KB 对齐且无环、且每个物理页均属于该租户注册的 GPA/DMA 白名单；当 `PSDT=0b01/0b10`（SGL）时，逐项解析 16 字节 SGL 描述符（Data Block/Bit Bucket/Segment/Last Segment），拦截 Segment 链表成环、超长深度、总长度与 `NLB` 不符或指向宿主机未授权物理内存；4）单元测试覆盖合规 PRP/SGL 读写放行、`SLBA + NLB` 64 位回绕越界拦截、跨租户 `NSID` 访问、I/O 队列注入 Sanitize 命令与 SGL 链表成环/指向宿主物理页阻断。

---

# nvme_guard — 租户 NVMe I/O SQE 安全核验组件

纯 C++17、零外部依赖的数据面核验库。在租户 I/O Submission Queue 的 SQE 被转发到物理 NVMe 盘或 NVMe-oF 目标之前，对原始 64 字节 SQE、PRP 列表与 16 字节 SGL 链做严格解析与策略校验，任一检查失败即返回精确错误码并阻断下发。

## 目录结构

- `include/nvme_guard/nvme_guard.hpp`：公共 API（策略、DMA 内存抽象、解析结果、报告、入口函数）。
- `src/nvme_guard.cpp`：SQE/SGL 小端解析、操作码与 NSID 策略、LBA 区间与溢出保护、PRP 行走、SGL 链行走、DMA 白名单授权。
- `tests/test_nvme_guard.cpp`：自带微型 CHECK 框架与 `FakeDmaMemory`，18 个用例 / 126 项断言，覆盖任务要求的全部攻防场景。
- `CMakeLists.txt`：静态库 `nvme_guard` + 测试可执行文件 + CTest，所有目标均带 `-std=c++17 -Wall -Wextra -Wconversion -Werror`。
- `Makefile`：等价的 `make test` 快捷入口。

## 构建与测试

```sh
# 方式一：Makefile（使用环境中的 CXX，默认 clang++）
make test

# 方式二：CMake + CTest
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure

# 方式三：直接使用题目规定的严格标志编译
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
  -Iinclude src/nvme_guard.cpp tests/test_nvme_guard.cpp -o nvme_guard_tests
./nvme_guard_tests
```

额外验证已通过：`-Wshadow -Wpedantic -Werror` 零警告，以及 `-fsanitize=address,undefined` 下全部用例通过。

## SQE 线格式（按 NVMe 规范，小端）

| 字节偏移 | 字段 | 说明 |
| --- | --- | --- |
| `0` | `OPC` | 操作码 |
| `1` | `FUSE[1:0]` / `PSDT[7:6]` | 融合位；物理区域描述符类型（`00`=PRP，`01`=SGL Data/BitBucket，`10`=SGL Segment/LastSegment，`11`=保留） |
| `2..3` | `CID` | 命令 ID |
| `4..7` | `NSID` | 命名空间 ID（`0`/`0xFFFFFFFF` 对 I/O 非法） |
| `16..23` | `MPTR` | 元数据指针（本组件不处理元数据路径） |
| `24..31` | `PRP1` / `SGL1.address` | DPTR 第一个 qword |
| `32..39` | `PRP2` / `SGL1.length(32..35)`+保留+标识符字节(`39`) | DPTR 第二个 qword；SGL 标识符高 4 位为类型、低 4 位为子类型 |
| `40..43` | `CDW10` | `SLBA[31:0]` |
| `44..47` | `CDW11` | `SLBA[63:32]` |
| `48..51` | `CDW12` | `NLB[15:0]`（0-based，块数 = `NLB + 1`） |
| `52..63` | `CDW13..CDW15` | 命令专用 dword |

> 注意：`CDW10` 位于字节 40（`0x28`），`PRP1` 位于字节 24、`PRP2` 位于字节 32（字节 16 是 `MPTR`）。实现与 Linux `nvme_common_command`、Windows `NVME_COMMAND`、SPDK `spdk_nvme_cmd` 及 IBM z/VM 硬件映射一致。

## 校验流水线

入口：`nvme_guard::verify_io_sqe(const uint8_t* sqe, const TenantPolicy&, const DmaMemory&)`，返回 `VerificationReport`（`error == Error::kOk` 才可下发）。

1. **严格解析**：空指针、`PSDT=0b11`、`FUSE=0b11` 直接拒绝；所有多字节字段按小端显式解码。
2. **操作码闸门**（I/O 队列上下文，默认 default-deny）：
   - 无条件拦截特权 Admin/危险操作码：`FirmwareCommit 0x10`、`DeviceSelfTest 0x14`、`FormatNvm 0x80`、`SecuritySend/Receive 0x81/0x82`、`Sanitize 0x84`，即使租户策略误加白名单也拒绝（`kOpcodeBlockedAdmin`）。
   - Vendor Specific 区间 `0xC0..0xFF` 必须在 `TenantPolicy::allowed_opcodes` 显式列出，否则 `kVendorOpcodeDenied`。
   - 其余操作码须命中白名单；白名单为空时使用内置安全 I/O 集 `{Flush 0x00, Write 0x01, Read 0x02, Compare 0x05, WriteZeroes 0x08}`。
3. **NSID 隔离**：`NSID` 必须存在于该租户 `namespaces`，否则 `kNsidNotAuthorized`（跨租户）；`0`/`0xFFFFFFFF` 为 `kNsidInvalid`。
4. **LBA 区间与溢出**（仅 `0x01/0x02/0x05/0x08`）：`block_count = (CDW12 & 0xFFFF) + 1`，用无符号检查加法计算 `end = SLBA + block_count`，回绕即 `kLbaOverflow`（因此 `SLBA=UINT64_MAX` 无法靠回绕成小上界绕过）；随后要求 `[SLBA, end)` 完整包含在该 NSID 的某条半开区间 `LbaRange{start, end_exclusive}` 内，否则 `kLbaRangeDenied`。传输字节数 `T = block_count * block_size` 同样做溢出检查。
5. **DPTR 核验**：
   - `PSDT=00`（PRP）：`PRP1` 允许低 12 位页内偏移，首页贡献 `min(T, 4096 - offset)`；剩余为 0 时仅靠 PRP1；剩余 ≤ 4096 时 `PRP2` 必须是 4KiB 对齐的直接数据页；剩余 > 4096 时 `PRP2` 指向链式 PRP List。链契约：每个 4KiB 列表页槽位 `0..510` 为数据 PRP，槽位 `511` 为下一个列表页 GPA（必须 4KiB 对齐、`0` 表示链终止）；行走 `ceil(remaining/4096)` 个数据页，用已访问集合检测成环、用 `max_prp_list_pages` 限深；列表页与每个数据页都必须通过 DMA 白名单授权，读不到列表返回 `kDmaMemoryFault`。
   - `PSDT=01/10`（SGL）：先校验 `PSDT` 与内联 `SGL1`（SQE 字节 24..39 的完整 16 字节描述符）类型一致（`01` 要求 Data Block/Bit Bucket 叶节点；`10` 要求 Segment/Last Segment 链节点）。迭代展开 Segment 指向的描述符数组（段长必须为正且是 16 的倍数），逐项解析类型 `0 Data Block / 1 Bit Bucket / 2 Segment / 3 Last Segment`，保留类型（含 `0xF` Vendor）一律 `kSglBadType`。Segment 目标地址做已访问集合环检测（`kSglCycle`）、链深与描述符总数上限（`kSglTooDeep`）；Data Block 的 `[addr, addr+len)` 与 Segment 数组本身都必须完整落在租户 GPA/DMA 白名单内（`kSglAddressUnauthorized`/`kSglAddressOverflow`）；Bit Bucket 长度计入传输但不访问内存；最后所有载荷长度之和必须严格等于 `T`（`kSglLengthMismatch`）。

## 策略与内存抽象

```cpp
nvme_guard::TenantPolicy policy;
policy.tenant_id = 1001;
nvme_guard::NamespacePolicy ns;
ns.nsid = 1;
ns.block_size = 512;                 // 2^LBADS，常见 512 / 4096
ns.lba_ranges.push_back({0, 4096});  // 获批半开 LBA 分区 [0,4096)
policy.namespaces.push_back(ns);
policy.dma_ranges.push_back({0x100000, 0x400000}); // 租户注册 GPA 区间
// policy.dma_pages.push_back(0x200000);            // 或逐页注册
// policy.allowed_opcodes = {0x01,0x02,0x05,0x08}; // 留空用内置安全集

class MyDmaMemory : public nvme_guard::DmaMemory {
    bool read(std::uint64_t gpa, void* dst, std::size_t n) const override;
};

auto report = nvme_guard::verify_io_sqe(sqe64, policy, dma);
if (!report.ok()) { /* 丢弃/拒绝该 SQE，并记录 report.error/message */ }
```

`DmaMemory` 使同一套核验逻辑既能接 SPDK/vDPA 的真实 DMA 映射，也能在单元测试中用页支撑的 `FakeDmaMemory` 模拟“租户页”与“宿主机物理页”。

## 测试覆盖映射

| 任务要求场景 | 用例 |
| --- | --- |
| 合规 PRP 读写/对比/写零放行（含页内偏移、直接 PRP2、单页） | `prp_lba_commands_compliant` |
| 合规 PRP 链式 List（跨 2 个列表页、512 数据页）放行 | `prp_list_chain_compliant` |
| 合规 SGL（PSDT=01 内联 Data Block；PSDT=10 Segment→LastSegment 链含 Bit Bucket）放行 | `sgl_inline_data_ok_and_length_mismatch`、`sgl_segment_chain_compliant` |
| `SLBA=UINT64_MAX` / 近顶回绕越界拦截 | `lba_overflow_and_bounds` |
| 分区边界与部分重叠拦截 | `lba_overflow_and_bounds` |
| 跨租户 `NSID` 访问 / 保留 NSID | `cross_tenant_nsid_blocked` |
| I/O 队列注入 Sanitize `0x84`（及 Format/FW Commit 等） | `admin_smuggle_and_vendor_blocked` |
| 未白名单 Vendor Opcode 拦截、显式白名单放行 | `admin_smuggle_and_vendor_blocked` |
| SGL Segment 自环 / 双节点环 | `sgl_chain_cycle_blocked` |
| SGL 链超长深度 | `sgl_depth_limit_blocked` |
| SGL Data/Segment 指向宿主机未授权物理页 | `sgl_host_physical_page_blocked` |
| PRP 链成环 / 指针未 4K 对齐 / 链截断 / 链超深 / 页未授权 | `prp_chain_*`、`prp_page_outside_whitelist_blocked` |
| SGL 总长度不符、保留类型、段长非法、DMA 读故障、策略非法、空指针 | 对应 `sgl_*`、`policy_and_null_inputs` |
