服务器动态信任根（DRTM）固件验证平台在离线审计 Intel TXT（Trusted Execution Technology）`GETSEC[SENTER]` 启动快照时，需要核验 SINIT 认证代码模块（ACM）头结构、TXT 堆（TXT Heap）多段表边界以及 DMA 保护内存区域（PMR/DPR）的覆盖完整性，以阻断恶意 BIOS 或外设 DMA 在测量窗口内篡改 MLE（Measured Launch Environment）镜像。请为该 C++17 验证宿主开发可嵌入的 Intel TXT 启动安全校验与 DMA 隔离裁决引擎。

二进制结构与度量规范：引擎须解析三类紧密耦合的底层二进制数据结构：1）SINIT ACM 头部（小端序）：包含 `ModuleType=2`、`ModuleSubType`、`HeaderLen`（按 4 字节字计）、`HeaderVersion`、`ChipsetID`、`Flags`（含调试签名位 `DEBUG_SIGNED`）、`ModuleVendor=0x8086`、`Size`（4 字节字长）、`KeySize`、信息表 UUID 与 `SinitMinMleHdrVer`、`Capabilities` 字段；2）TXT 配置寄存器快照与 `DPR`（DMA Protected Range）寄存器（锁定位 `LOCK`、保护区大小 MB 字段与顶端基址 `TOP`），以及低/高受保护内存区（`VTD_PMRL_BASE/SIZE`、`VTD_PMRH_BASE/SIZE`）；3）TXT Heap 连续四段长度前缀表：`BiosData`、`OsMleData`、`OsSinitData`（含 `Version`、`MlePageTableBase`、`MleSize`、`MleHdrBase`、`VtdPmrlBase/Limit`、`VtdPmrhBase/Limit`、`LcpPoBase/Size`）与 `SinitMleData`（含 `SinitMleDataSize`、`BiosAcmId`、`MleHash`、`PolicyControl`）。内置标准 SHA-256 对 SINIT ACM 主体、MLE 镜像页序列及 `OsSinitData` 关键参数计算扩展度量链，模拟 PCR17/PCR18 扩展值（`PCR_new = SHA256(PCR_old || Digest)`）。

安全不变量与隐蔽攻击拦截：1）堆表边界与整数溢出检查：四段 TXT Heap 表的 64 位长度之和与各段起始偏移必须严格落入 `[TXT_HEAP_BASE, TXT_HEAP_BASE + TXT_HEAP_SIZE)`，防止某段声明超大长度引发 64 位回绕从而将后续 `SinitMleData` 伪造在堆外可控内存中；2）PMR/DPR 全覆盖与对齐不变量：`VTD_PMRL_BASE/SIZE` 须按 2MB 对齐，且 MLE 镜像加载区间与 MLE 页表区间必须完整被 PMR 或已锁定的 DPR 区域覆盖，杜绝“部分页暴露在 DMA 保护区外”的 TOCTOU 篡改窗口；同时 `DPR.LOCK=0` 的未锁定快照直接判为不安全；3）调试标志与版本防降级：生产策略下拒绝 `Flags` 置位 `DEBUG_SIGNED` 的 SINIT 模块，并强制 `MleHdrVersion >= SinitMinMleHdrVer`；4）重叠区间阻断：SINIT ACM 载入区、TXT Heap、MLE 镜像区与 LCP 策略区之间严禁存在任何物理地址重叠；5）PCR17/18 度量链一致性：重算的 MLE 哈希与扩展后 PCR 值必须与 `SinitMleData` 及预期策略清单严格一致（常量时间比较）。

组件完全基于 C++17 标准库实现，无第三方依赖，在 macOS 下启用 `-Wall -Wextra` 可干净构建；配套自包含测试用例需覆盖合法 `SENTER` 快照度量链、TXT Heap 64 位长度回绕、MLE 部分越出 PMR 边界、DPR 未锁定、跨区域物理重叠及调试签名 ACM 拒判。

## 实现结构

- `include/txt_verify/sha256.hpp`：标准 SHA-256、Digest、常量时间比较。
- `include/txt_verify/txt_verify.hpp`：ACM/Heap/DPR/PMR 结构、解析 API、裁决 API。
- `src/sha256.cpp`：SHA-256 压缩与扩展。
- `src/txt_verify.cpp`：二进制解析、边界/对齐/覆盖/重叠检查及 PCR 度量链。
- `tests/test_txt_verify.cpp`：自包含的正向与攻击夹具。

所有多字节字段均按小端序解析，地址与长度按 64 位无符号整数计算，并在每次加法和区间终点计算前做显式回绕检测。

## 二进制布局

SINIT ACM 头（偏移为字节）：

| 偏移 | 字段 |
| --- | --- |
| `0x00` | `ModuleType`，必须为 `2` |
| `0x04` | `ModuleSubType` |
| `0x08` | `HeaderLen`（4 字节字数） |
| `0x0C` | `HeaderVersion` |
| `0x10` | `ChipsetID` |
| `0x14` | `Flags`，bit0 为 `DEBUG_SIGNED` |
| `0x18` | `ModuleVendor`，必须为 `0x8086` |
| `0x1C` | `Size`（整个模块的 4 字节字数） |
| `0x20` | `KeySize`（4 字节字数） |
| `0x24` | `ScratchSize`（4 字节字数） |
| `0x28` | 16 字节信息表 UUID |
| `0x38` | `SinitMinMleHdrVer` |
| `0x3C` | `Capabilities` |

ACM 主体度量为 `ACM[HeaderLen*4 : Size*4]`。`Size` 必须覆盖完整的头部且不得超出快照缓冲区。

TXT Heap 固定四段，每段先放一个 8 字节小端总长度（含该 8 字节前缀），段顺序为 `BiosData`、`OsMleData`、`OsSinitData`、`SinitMleData`。`OsSinitData` 从段首开始：

| 段内偏移 | 字段 |
| --- | --- |
| `0x00` | 8 字节段长度 |
| `0x08` | `Version` |
| `0x10` | `MlePageTableBase` |
| `0x18` | `MleSize` |
| `0x20` | `MleHdrBase` |
| `0x28` | `VtdPmrlBase` |
| `0x30` | `VtdPmrlLimit` |
| `0x38` | `VtdPmrhBase` |
| `0x40` | `VtdPmrhLimit` |
| `0x48` | `LcpPoBase` |
| `0x50` | `LcpPoSize` |

`SinitMleData` 从段首开始：

| 段内偏移 | 字段 |
| --- | --- |
| `0x00` | 8 字节 `SinitMleDataSize`（即段长度） |
| `0x08` | 32 字节 `BiosAcmId` |
| `0x28` | 32 字节 `MleHash` |
| `0x48` | `PolicyControl` |

DPR 寄存器 `raw` 的位域为：bit0 `LOCK`，bits7:4 保护区大小（单位 MB），bits31:20 `TOP`（按 1 MB 粒度编码）。保护区间为 `[TOP - size_MB*1MB, TOP)`。`LOCK=0` 无条件拒绝。

`VTD_PMRL_BASE/SIZE` 与 `VTD_PMRH_BASE/SIZE` 均以字节为单位；低/高 PMR 的基址和大小均要求 2 MB 对齐。OsSinitData 中的 `Limit` 可写成排他终点 `Base+Size`，也兼容包含式末字节 `Base+Size-1`。

## 度量链

```text
acm_digest = SHA256(ACM body)
os_digest  = SHA256(version || 0 || page_table_base || mle_size ||
                    mle_hdr_base || pmrl_base || pmrl_limit ||
                    pmrh_base || pmrh_limit || lcp_base || lcp_size)
mle_digest = SHA256(concat(SHA256(page_0), SHA256(page_1), ...))

PCR17 = SHA256(SHA256(0^32 || acm_digest) || os_digest)
PCR18 = SHA256(PCR17 || mle_digest)
```

`os_digest` 的规范化序列为 `u32 version`、`u32 reserved=0`、随后 9 个 `u64` 字段，按小端序排列。所有摘要与预期策略比较均使用常量时间比较，不提前返回。

## 裁决语义

`verify_launch()` 汇总所有可发现的错误，而不是在首错处静默通过。主要不变量：

- TXT Heap 每段起点必须位于 `[BASE, BASE+SIZE)`，终点不得越过堆尾；绝对地址加法溢出会报告 `HeapLengthOverflow`。
- 非零 `MleSize` 必须与提供的 MLE 页序列长度完全一致；零 MLE 或零页大小不能跳过度量。
- MLE 镜像与 MLE 页表区间必须被 PMRL、PMRH、已锁定 DPR 的并集完整覆盖。
- SINIT ACM 载入区、TXT Heap、MLE 镜像区、LCP 策略区两两不得相交。
- 生产模式下 `DEBUG_SIGNED` 直接拒绝；`MleHdrVersion < SinitMinMleHdrVer` 直接拒绝。
- `SinitMleData.MleHash`、`BiosAcmId`、`PolicyControl`、ACM 摘要、OsSinitData 摘要、PCR17、PCR18 必须与 `ExpectedPolicy` 严格一致。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

测试覆盖：合法 SENTER 快照、SHA-256 标准向量与增量更新、TXT Heap 64 位长度回绕、SinitMleData 越堆、MLE 部分越出 PMR、MLE 页表越出 PMR、DPR 未锁定、跨区物理重叠、调试签名 ACM、MLE 版本降级、PMR 对齐、MLE 哈希/PCR/策略控制篡改及 ACM 头非法。

## 嵌入示例

```cpp
#include "txt_verify/txt_verify.hpp"

txtv::LaunchSnapshot snapshot;
snapshot.sinit_acm.load_base = acm_load_address;
snapshot.sinit_acm.bytes = acm_bytes;
snapshot.heap.base = txt_heap_base;
snapshot.heap.size = txt_heap_size;
snapshot.heap.bytes = heap_snapshot;
snapshot.mle.bytes = mle_pages;
snapshot.mle.page_size = 4096;
snapshot.registers.dpr_raw = dpr_msr_snapshot;
snapshot.registers.vtd_pmrl_base = pmrl_base;
snapshot.registers.vtd_pmrl_size = pmrl_size;
snapshot.registers.vtd_pmrh_base = pmrh_base;
snapshot.registers.vtd_pmrh_size = pmrh_size;
snapshot.expected = trusted_policy;
snapshot.mle_hdr_version = mle_header_version;

const txtv::VerificationReport report = txtv::verify_launch(snapshot);
if (!report.ok()) {
    for (const txtv::Issue& issue : report.issues) {
        audit_log(txtv::issue_code_name(issue.code), issue.detail);
    }
    reject_launch();
}
```
