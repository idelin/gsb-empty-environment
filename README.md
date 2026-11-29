# cmaf_audit — fMP4 / CMAF + CENC 安全审计静态库

零第三方依赖的 C++17 静态库，用于在流媒体安全网关转发或解密不可信
fMP4 / CMAF 分片（`moof` + `mdat`，ISO/IEC 14496-12 与 ISO/IEC 23001-7
Common Encryption `cenc` / `cbcs`）之前，离线解析大端 Box 流与加密元数据，
拦截越界内存访问、子样本长度不匹配与 AES-CTR 密钥流复用。

## 审计能力

### 1. Box 树与样本物理区间核算

- 严格递归解析大端 Box：32 位与 64 位（largesize）尺寸、`size == 0`
  延伸至缓冲末尾；拒绝 `size < 8`、64 位 `largesize < 16`、头部/载荷截断、
  子 Box 越出父 Box 边界。
- 每个 `moof` 校验恰好一个 `mfhd`，媒体序列号必须严格单调递增，
  重复或倒退判定为重放。
- 解析 `traf/tfhd`（`track_ID`、`base_data_offset`、`default_sample_size`、
  `default-base-is-moof`）与全部 `trun`（`sample_count`、有符号 32 位
  `data_offset`、逐样本 `duration/size/flags/composition_time_offset`）。
- 精确计算样本物理区间 `[sample_off, sample_off + sample_size)`，
  所有加法使用溢出检查：
  - 区间必须完全落在对应 `mdat` 载荷内，禁止回指 `moof` 或越出文件尾；
  - 同分片样本区间两两不得非法重叠（相邻相接允许）。

### 2. `senc` / `saiz` / `saio` 一致性与子样本越界

- 解析 `saiz`（默认或逐样本辅助信息长度）、`saio`（v0/v1 偏移）、
  `senc`（8/16 字节 IV，`flags & 0x02` 时的子样本
  `(uint16 clear, uint32 protected)` 序列）。
- 强制校验：
  - `senc.sample_count` 必须等于该 `traf` 全部 `trun` 样本总数；
  - `saiz` 条目长度之和必须等于 `senc` 实际记录字节数；
  - `saio` 偏移与 `saiz` 长度必须与 `senc` 记录区首尾严丝合缝；
  - 启用子样本时，每个样本的 `sum(clear + protected)` 必须严格等于
    其 `trun` 样本大小，拦截解密器越界读写。

### 3. AES-CTR（`cenc`）IV 复用跨分片检测

在同一 `(track_ID, KID)` 维度下跨连续 `moof` 追踪每条 `senc` 记录：

- 8 字节 IV 视为 64 位块计数器初始值（高 64 位前缀为 0）；
  16 字节 IV 拆为高 64 位前缀与 64 位计数器；
- 块计数跨度按密文字节数 `ceil(protected_bytes / 16)` 计算，
  计数器回绕直接报错；
- 相同 IV 报 `kIvReuse`；高 64 位前缀相同且计数器区间重叠报
  `kCtrCounterOverlap`（Two-Time Pad）；
- `cbcs` 方案不进行 CTR 密钥流复用判定。

## 接口

公共接口位于 `include/cmaf_audit/cmaf_audit.h`，零暴露内部头文件。

```cpp
#include "cmaf_audit/cmaf_audit.h"

// 一次性审计完整缓冲
cmaf_audit::AuditResult result =
    cmaf_audit::auditBuffer(data, size);
if (!result.ok()) {
    for (const auto& err : result.errors) {
        // err.code / err.message / err.offset
    }
}

// 增量喂入连续分片（内部维护序列号与 IV 历史）
cmaf_audit::Auditor auditor;
for (const auto& chunk : chunks) {
    const auto& r = auditor.feed(chunk.data(), chunk.size());
    if (!r.ok()) break;  // 首个致命错误即停止
}
```

`AuditResult::fragments` 给出每个分片、每条 track、每个样本的物理偏移、
IV 与子样本明细，可直接用于后续解密管线的边界规划。

## 构建与测试

要求 C++17 与 CMake >= 3.16，无任何第三方依赖。

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库与测试均以
`-std=c++17 -Wall -Wextra -Wconversion -Werror -Wpedantic`
编译，零告警。产物为静态库 `libcmaf_audit.a`。

## 目录结构

- `include/cmaf_audit/cmaf_audit.h` — 公共 API 与错误码
- `src/box_parser.cpp` — 大端 Box 递归解析
- `src/samples.cpp` — `tfhd/trun` 样本物理区间核算
- `src/cenc.cpp` — `senc/saiz/saio/tenc` 审计与 CTR IV 追踪
- `src/auditor.cpp` — 分片编排、状态机与一次性接口
- `tests/` — 自包含测试框架、fMP4 构造器与 31 个单元测试

## 错误码语义

错误码名称通过 `auditErrorCodeName()` 获取，覆盖 Box 结构畸形、
序列号重放、样本越界/重叠、CENC 元数据失配、子样本越界以及
CTR 计数器溢出/IV 复用/计数器区间重叠等全部致命违例。
