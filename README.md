# luks2guard — 零依赖 C++17 LUKS2 元数据安全核验库

企业全盘加密管理代理 / 机密镜像解锁服务在把不可信 LUKS2 卷交给内核
`dm-crypt` 映射之前，需要一道嵌入卷管理服务的元数据安全门禁。本库用纯
C++17（仅标准库，无 OpenSSL / json-c 等外部依赖）实现：

- 内置 FIPS 180-4 纯 C++17 **SHA-256** 与流式 API、常量时间比较；
- 内置**精简严格 JSON 解析器**（RFC 8259 子集）：拒绝重复键、超深嵌套、
  尾随垃圾、非法数字/转义与字符串控制字符；
- 严格解析 LUKS2 主/备二进制头（4096 字节扇区）与紧随其后的 JSON 区，
  独立重算头部校验和并做 64 字节常量时间比对；
- 强制 Keyslot KDF 与加密套件安全策略，阻断 Argon2id 参数不足、
  `pbkdf2-sha1` / `aes-ecb` / `aes-cbc-plain` 等降级；
- 对主头区、备头区、全部 `keyslot.area` 与 `segment` 执行全局物理偏移
  **两两严格不重叠**审计（含 uint64 溢出保护与卷总大小边界）。

所有目标均按
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译，零警告；测试在
ASan + UBSan 下同样全部通过。

## 磁盘格式契约

实现遵循 LUKS2 磁盘格式规范 1.1.x 的现代二进制头布局（`struct
luks2_hdr_disk`，打包为固定 4096 字节扇区）。整数均为小端序。

| 偏移 | 长度 | 字段 | 核验规则 |
|---:|---:|---|---|
| `0` | 6 | `magic` | 主头 `4C 55 4B 53 BA BE`（`LUKS\xba\xbe`）；备头 `53 4B 55 4C BA BE`（`SKUL\xba\xbe`） |
| `6` | 2 | `version` (LE u16) | 必须为 `2` |
| `8` | 8 | `hdr_size` (LE u64) | 必须是 2 的幂且在 `16384`（16 KiB）–`4194304`（4 MiB） |
| `16` | 8 | `seqid` (LE u64) | 主/备必须一致（冲突即拒绝） |
| `24` | 48 | `label` | 可打印 ASCII，NUL 结尾 |
| `72` | 32 | `checksum_alg` | 必须为 `sha256` |
| `104` | 64 | `salt` | 每副本独立随机盐（不要求主备相同） |
| `168` | 40 | `uuid` | 规范 `8-4-4-4-12` UUID；主/备必须一致 |
| `208` | 48 | `subsystem` | 可选标签 |
| `256` | 8 | `hdr_offset` (LE u64) | 本副本在设备上的实际起始偏移：主头必须为 `0`，备头必须等于主头 `hdr_size`（拦截自指错误） |
| `264` | 184 | 保留填充 | 规范要求全零（非零给出告警） |
| `448` | 64 | `csum` | SHA-256 摘要占前 32 字节，其余 32 字节零填充 |
| `512` | 3584 | 扇区填充 | 规范要求全零（非零给出告警） |
| `4096` | `hdr_size-4096` | JSON 元数据区 | NUL 终止 C 字符串，未用尾部零填充；校验覆盖**整个区** |

整体布局：

```
设备偏移 0                          H=hdr_size                         2H
[ 主二进制头 4096 ][ 主 JSON 区 H-4096 ][ 备二进制头 4096 ][ 备 JSON 区 H-4096 ]
```

备头魔数位于偏移 `H`；备头自身的 `hdr_size` 必须与主头一致。

**校验和算法**（与 cryptsetup 一致）：对
`binary_sector[0,448) ‖ 64 个零字节（逻辑清零 csum） ‖ binary_sector[512,4096) ‖ JSON 区全部 H-4096 字节`
计算 SHA-256，得到 32 字节摘要，拼成 `摘要 ‖ 32 个零字节` 的 64 字节期望
值，与头部 64 字节 `csum` 做固定长度常量时间比较。因此单侧篡改、JSON
篡改或 `hdr_offset` 自指改动都会使校验失败（若攻击者重算 csum，后续的
策略与区间语义审计仍然独立生效）。

## 安全策略默认基线（`luks2guard::Policy`）

| 策略项 | 默认值 | 说明 |
|---|---|---|
| `argon2id_min_time` | `4` | Argon2id `time`（t_cost）下限 |
| `argon2id_min_memory_kib` | `262144`（256 MiB） | Argon2id `memory`（m_cost，KiB）下限 |
| `max_json_depth` | `32` | JSON 嵌套容器深度上限 |
| `accept_string_integers` | `true` | 兼容部分 LUKS2 序列化把 uint64 写成十进制字符串 |

加密套件白名单（仅作用于 `segments[*].encryption`）：

- `aes-xts-plain64` 且 `key_size == 64`（512 位 XTS 密钥材料）；
- 认证加密 `aes-gcm-random` 且 `key_size ∈ {16,24,32}`（AES-128/192/256）。

其余套件一律拒绝；错误信息会对包含 `ecb` / `cbc` 的降级套件给出明确提示。
所有 `keyslots` 条目（含 `type:"luks2"`）的 `kdf.type` 必须为 `argon2id`
且满足上述时间/内存基线；`pbkdf2`（含 `pbkdf2-sha1`）与任何其他 KDF 均拒绝。

## 物理区间全局审计

收集并审计以下带标签区间 `[offset, end)`（半开）：

- `primary-header` = `[0, hdr_size)`
- `backup-header` = `[hdr_size, 2*hdr_size)`
- `keyslot:<id>.area` = `area.offset + area.size`
- `segment:<id>` = `offset + size`；`size:"dynamic"` 时为 `[offset, volume_size)`

每个区间先做 `offset + size` 的 uint64 溢出保护与 `end <= volume_size`
边界检查，再对所有区间做 O(n²) 两两严格不重叠判定：
`a.offset < b.end && b.offset < a.end` 即重叠并报错。恶意构造的 Keyslot
侵入数据段、侵入备份头，或 Segment 回压 Keyslot 都会被拦截。

## 目录结构

```
include/luks2_guard/sha256.hpp   # SHA-256 流式接口与常量时间比较
include/luks2_guard/json.hpp      # 严格 JSON DOM/解析器与字段读取
include/luks2_guard/luks2.hpp    # LUKS2 格式常量、Policy、报告与核验 API
src/sha256.cpp                   # 纯 C++17 SHA-256 实现
src/json.cpp                     # 严格 JSON 递归下降解析器
src/luks2.cpp                    # 头部/校验和/JSON 策略/区间审计/文件读取/报告
tools/luks2_verify.cpp           # 命令行核验工具
tests/luks2_fixture.hpp          # 合规 LUKS2 主备镜像构造器（含重封校验和）
tests/luks2_tests.cpp            # 145 项检查的零框架单元测试
CMakeLists.txt                   # 库 + 测试 + CLI + CTest（严格警告标志）
Makefile                         # 等价的零配置严格标志构建
scripts/check.sh                 # 一键 CMake/CTest + Makefile 全量验证
```

## 构建与测试

要求 C++17 编译器（已在 Apple clang 21 / macOS arm64 验证；代码为可移植
C++17）与 CMake ≥ 3.16（可选）。

### CMake + CTest（推荐）

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

CTest 包含 1 个单元测试目标与 6 个 CLI 端到端用例（合规镜像接受；
校验和篡改、区间重叠、seqid 冲突、pbkdf2-sha1、ECB 降级镜像均被拒绝）。

### 直接用任务指定的严格标志

```bash
make test          # 使用 -std=c++17 -Wall -Wextra -Wconversion -Werror 构建并运行
make               # 仅构建 build-manual/luks2_tests 与 build-manual/luks2_verify
./scripts/check.sh # 依次跑 CMake/CTest 与 Makefile 全量验证
```

也可手动编译：

```bash
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
  tests/luks2_tests.cpp src/sha256.cpp src/json.cpp src/luks2.cpp \
  -o luks2_tests && ./luks2_tests
```

## 库 API 用法

```cpp
#include "luks2_guard/luks2.hpp"

int main() {
    luks2guard::Policy policy;                 // 可用默认安全基线
    // 场景 A：直接给文件/块设备路径（库只读取所需元数据前缀，文件大小即卷大小）
    luks2guard::VerifyResult r = luks2guard::verifyFile("/dev/sdb3", policy);

    // 场景 B：服务自行读取元数据前缀（须覆盖两份完整副本，>= 2*hdr_size）
    // luks2guard::VerifyResult r =
    //     luks2guard::verifyMetadata(buf.data(), buf.size(), /*volume_size=*/disk_size, policy);

    if (!r.valid) {
        for (const std::string& e : r.errors)  { /* 阻断映射，记录审计事件 */ }
        for (const std::string& w : r.warnings) { /* 非致命告警 */ }
        return 1;
    }
    // r.primary / r.backup：头部字段与 checksum_valid
    // r.keyslots / r.segments / r.regions：结构化审计结果
    return 0;
}
```

`verifyMetadata` 对畸形输入不抛异常（内部兜底），所有问题汇入
`VerifyResult::errors`；`formatReport(result)` 可直接输出人类可读报告。

### CLI

```bash
luks2_verify <image-file> [--volume-size <bytes>]
             [--min-argon2-time <n>] [--min-argon2-memory-kib <n>]
             [--max-json-depth <n>]
# 退出码：0 接受；1 拒绝或文件不可读；2 参数错误
```

## 测试覆盖与任务要求对照

| 任务要求 | 测试入口（`tests/luks2_tests.cpp`） |
|---|---|
| 合规 LUKS2 主/备头 + Argon2id Keyslot 全链路 | `testCompliantDualHeaderImage` |
| 内置 SHA-256 正确性 | `testSha256KnownVectors`（空串/`abc`/双块向量/百万 `a` 流式） |
| 头部 SHA-256 篡改（主 JSON、主二进制、备单侧） | `testChecksumTamperDetection` |
| 弱 PBKDF2 / pbkdf2-sha1 与弱 Argon2 参数拦截 | `testKdfAndCipherDowngradeRejection`、`testAllowedGcmAndArgon2Boundaries` |
| ECB / CBC-plain / 未知套件 / XTS 密钥长度降级拦截 | `testKdfAndCipherDowngradeRejection` |
| Keyslot↔Segment、Keyslot↔备份头、Segment↔Keyslot 重叠 | `testPhysicalOverlapAudit` |
| uint64 溢出、区间越界、dynamic 段重叠 | `testPhysicalOverlapAudit` |
| 备份头 `seqid` 冲突、uuid 分歧 | `testBackupSeqidAndUuidConflict` |
| `hdr_offset` 自指错误（主/备） | `testBackupSeqidAndUuidConflict` |
| 魔数/version/hdr_size 非法、输入截断 | `testStructuralHeaderValidation` |
| 重复 JSON 键、超深嵌套、坏 JSON、`config.json_size` 矛盾 | `testJsonParserStrictness`、`testJsonAttackVariants` |
| `digests`/`tokens`/`config` 严格解析 | `testCompliantDualHeaderImage`、`testWeakDigestWarning`、`testJsonAttackVariants` |
| 文件 API 与真实 CLI 端到端 | `testFileApiAndWriteCliFixtures` + CTest `cli_*` 用例 |

测试夹具 `tests/luks2_fixture.hpp` 用库自身的 SHA-256 按真实布局构造
主/备镜像并正确重封校验和，因此语义/策略/区间测试不会被校验和失败掩盖；
篡改类用例则在封签后翻转字节或改写头部字段。

## 边界与设计说明

- 本库是**映射前元数据安全核验门禁**，不执行口令派生、密钥解封或
  dm-crypt 映射；它输出“可否安全交予内核”的结构化结论。
- `verifyMetadata` 只需包含两份头部副本的元数据前缀（最大约 8 MiB）；
  Keyslot/Segment 的二进制载荷不需要读取，区间审计基于 `volume_size`
  与 JSON 描述的算术关系。
- LUKS2 头部校验和是无密钥 SHA-256，不能防御“持有写权限并可重算
  校验和”的主动攻击者；本库针对不可信镜像/损坏/恶意构造元数据导致的
  密码学降级、主备分歧与物理区间覆盖（静默覆写密钥槽/数据区），其
  策略白名单与全局区间审计独立于校验和生效。
- 解析器与核验器均为确定性、无全局可变状态（除 SHA-256 实例外），
  可在管理服务中多线程按请求调用。
