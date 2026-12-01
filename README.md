# JBD2 原始日志准入核验库（C++17，零外部依赖）

云主机安全镜像挂载器在允许内核挂载携带未重放日志（Dirty Journal）的不可信 ext4
磁盘镜像前，需要一套可嵌入准入扫描服务的零外部依赖 C++17 JBD2（Journaling Block
Device v2）原始日志核验库。本仓库即为该库的完整实现：内置纯 C++17 CRC32C
Castagnoli，直接解析大端 JBD2 日志镜像字节，在kernel 挂载重放之前拦截恶意构造的
事务（校验和伪造、序列乱序、目标块越界、覆写引导/超级块/日志自身、畸形 revoke
计数等）。

## 任务规格（原文）

> 云主机安全镜像挂载器在允许内核挂载携带未重放日志（Dirty Journal）的不可信 ext4
> 磁盘镜像前，需要一套可嵌入准入扫描服务的零外部依赖 C++17 JBD2（Journaling Block
> Device v2）原始日志核验库（内置纯 C++17 CRC32C Castagnoli 实现，
> `-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译），直接解析大端 JBD2
> 日志镜像字节，提前拦截恶意构造的日志事务在内核挂载重放阶段覆写敏感元数据或触发
> 越界内存破坏。库须实现：
> 1. 严格解析 1024 字节大端 `journal_superblock_s`（魔数 `0xC03B3998`、块类型
>    `3`/`4`、`s_blocksize` 为 `[1024, 65536]` 的 2 的幂、`s_maxlen`、`s_first`、
>    `s_sequence`、`s_start`、`s_feature_incompat` 含 `CSUM_V3` 与 `64BIT`、
>    `s_uuid`），当启用校验和特性时重算超级块 CRC32C 并常量时间比对，拒绝畸形块
>    大小、越界 `s_first >= s_maxlen` 或非法特征位组合；
> 2. 从 `s_start` 起按环形日志缓冲区顺序扫描并验证连续完整事务
>    （`JBD2_DESCRIPTOR_BLOCK (1)` -> 数据块 -> 可选 `JBD2_REVOKE_BLOCK (5)` ->
>    `JBD2_COMMIT_BLOCK (2)`），校验每块头部魔数与递增 `h_sequence`、验证每个
>    `journal_block_tag3_t` 条目及 `COMMIT` 块的带 UUID 种子 CRC32C 校验和，并正确
>    处理 `JBD2_FLAG_SAME_UUID`、`JBD2_FLAG_ESCAPE`（首 4 字节魔数转义还原）与
>    `JBD2_FLAG_LAST_TAG`；
> 3. 执行重放目标物理块安全审计：对全部已提交且未被后续更高序列号 Revoke Block
>    撤销的目标物理块号 `t_blocknr`，强制校验其不超出文件系统总块数、严禁覆写只读
>    保护区（如引导扇区/超级块备份或日志自身所在物理块形成自修改环路）、并拦截单个
>    Revoke Block 中 `r_count` 小于头长或超出 `s_blocksize` 引发的内核越界读；
> 4. 单元测试覆盖合规带 Revoke 与 Escape 的多事务重放校验、CRC32C 篡改拦截、目标
>    块号越出分区边界/自覆写日志区拦截及畸形 `r_count` 越界拒绝。

## 目录结构

- `include/jbd2/crc32c.hpp`：公开 CRC-32C Castagnoli API（原始流式寄存器 + 标准
  校验和 + 常量时间比较）。
- `include/jbd2/jbd2.hpp`：核验库公开 API、错误码、`AuditPolicy` 与 `Report`。
- `src/crc32c.cpp`：编译期生成 256 项反射表的纯 C++17 CRC32C 实现。
- `src/jbd2.cpp`：超级块严格解析、环形事务扫描、tag/commit/超级块校验、revoke
  边界校验与重放目标安全审计。
- `tests/test_jbd2.cpp`：零依赖单元测试（自带大端 JBD2 镜像构造器，按内核语义生成
  真实 CSUM_V3/64BIT 镜像）与 `--emit-fixtures` 夹具导出。
- `tests/cli_smoke.sh`：CTest 端到端冒烟（生成夹具 -> CLI 接受/拒绝）。
- `tools/jbd2_verify.cpp`：命令行核验工具（人类可读报告 + `--json`），也是扫描服务
  集成方式的参考。
- `CMakeLists.txt`：静态库 `jbd2`、测试 `jbd2_tests`、CLI `jbd2_verify` 与 CTest。

## 构建与测试

要求 C++17 编译器与 CMake >= 3.16；无任何第三方依赖、无需网络。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库目标（以及测试、CLI）始终使用
`-std=c++17 -Wall -Wextra -Wconversion -Werror`（另加 `-Wpedantic -Wshadow
-Wold-style-cast`）编译，当前在 Apple Clang 21 下零告警。也可直接用规定标志编译：

```sh
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
    -c src/crc32c.cpp -o crc32c.o
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
    -c src/jbd2.cpp -o jbd2.o
```

仅运行单元测试：

```sh
./build/jbd2_tests
```

## 作为库嵌入

```cpp
#include "jbd2/jbd2.hpp"

jbd2::AuditPolicy policy;
policy.fs_total_blocks = ext4_superblock.s_blocks_count_lo; // 外层文件系统总块数
policy.fs_block_size = 1024;          // 可选：自动保护引导扇区/主备超级块
policy.blocks_per_group = 8192;       // 可选：ext4 s_blocks_per_group
policy.journal_ranges.push_back({journal_phys_start, journal_phys_start + journal_blocks});
// policy.protected_ranges.push_back({...}); // 额外只读区间，半开 [begin,end)

jbd2::Report report = jbd2::verify_jbd2_image(image_bytes, image_size, policy);
if (!report.ok()) {
    // report.error / error_string() / error_message / error_block 可直接入审计日志
    reject_image(report);
} else {
    // report.accepted_targets 即通过全部校验与安全审计的重放目标；
    // report.suppressed_targets 为被更晚高序号 Revoke 撤销的目标。
    allow_kernel_replay(image);
}
```

库是只读、线程安全的纯内存解析：不做文件 I/O、不按攻击者控制的尺寸分配、所有块/标签/
revoke 记录读取均先做边界检查；任何结构或校验失败都通过 `Report::error` 返回
（`Error` 枚举覆盖 27 种稳定错误码），不跨 API 抛异常。

## 命令行

```sh
# 合规镜像（含 Revoke + Escape 的多事务）应 ACCEPT，退出码 0
./build/jbd2_verify fixtures/valid_multi.img \
    --fs-blocks 1000000 --protect 8192:8194 --journal 50000:50128

# 篡改/攻击镜像应 REJECT，退出码 1；--json 输出机器可读结论
./build/jbd2_verify tampered_sb.img --fs-blocks 1000000 --json
```

参数：`--fs-blocks N`（边界审计必需）、`--fs-block-size N` 与
`--blocks-per-group N`（自动生成 ext4 超级块备份保护区）、`--protect B:E`
与 `--journal B:E`（可重复，半开区间）、`--no-boot-protect`、`--json`。

可用 `./build/jbd2_tests --emit-fixtures <dir>` 导出一组覆盖正/反例的 `.img` 夹具
（`valid_multi.img`、`tampered_sb.img`、`out_of_fs.img`、`self_journal.img`、
`bad_revoke.img`、`escape_only.img`）。

## 格式与校验和语义（与 Linux JBD2/CSUM_V3 对齐）

- 超级块位于镜像偏移 0，长度 1024，全部大端；关键字段偏移：`s_blocksize@0x0C`、
  `s_maxlen@0x10`、`s_uuid@0x14`、`s_feature_incompat@0xF0`、`s_first@0x100`、
  `s_sequence@0x104`、`s_start@0x108`、`s_checksum_type@0x110`、`s_chksum[0]@0x114`。
- CRC32C 采用内核 `crc32c()` 的原始反射寄存器约定（初始 `0xFFFFFFFF`、链路直接续算、
  不做最终异或）；标准校验值 `CRC32C("123456789") = 0xE3069283` 由单测锁定。
- 超级块校验和：对 `[0,0x114)` 与清零的 `s_chksum[0]` 字（共覆盖到 `0x118`）计算
  CRC32C（种子 `~0`），与存储值做常量时间比较。
- 校验种子 `j_csum_seed = CRC32C_raw(~0, s_uuid, 16)`；每个 tag3 的 `t_checksum` 为
  `CRC32C(seed, BE32(h_sequence))` 后续接**完整存储数据块**（Escape 后首 4 字节为
  0 的落盘形态）；COMMIT 块校验和存于 `commit_header.h_chksum[0]`（偏移 0x10），
  计算时该字清零，覆盖整个块。
- 事务语法：`DESCRIPTOR(1)`（内含若干 16 字节 `journal_block_tag3_t`；
  `SAME_UUID` 未置位时标签后随 16 字节内联 UUID，步长 32）→ 每个标签对应一个顺序
  数据块 → 可选 `REVOKE(5)`（16 字节头 + `r_count` 字节，64BIT 记录为 8 字节
  `be64` 块号）→ `COMMIT(2)`；同一事务三块 `h_sequence` 相同，事务间序号严格递增；
  环形遍历在 `s_maxlen` 处回绕到 `s_first`。
- Escape：数据块首 4 字节等于魔数 `0xC03B3998` 时，落盘首 4 字节被清零并置
  `JBD2_FLAG_ESCAPE`；核验库记录该标志并提供 `restore_escaped_magic()` 供重放前
  还原魔数。
- 审计规则：仅统计完整提交事务中的目标；若存在块号相同且 revoke 序号**严格大于**
  事务序号的 Revoke 记录，则该目标被抑制（对应任务要求的“后续更高序列号撤销”）。
  其余目标依次过 filesystem 边界、日志自身物理区间（自修改环路）、引导块/显式保护区/
  ext4 超级块备份区间。

## 测试覆盖

`jbd2_tests` 共 13 个用例 / 127 项断言，覆盖任务要求的全部场景并额外包含：

- CRC32C 标准向量、流式链算等价性与常量时间比较；
- 合规三事务（含 Revoke 抑制、Escape 数据块、非 SAME_UUID 内联 UUID、LAST_TAG
  位置）的完整校验与审计结果；
- 环形回绕扫描（事务跨 `s_maxlen -> s_first` 边界）；
- 同序号 Revoke 不抑制目标的严格语义；
- 超级块 UUID/字段/校验字篡改 → `SuperblockChecksum`；数据块/tag 校验字/commit
  体/commit 校验字篡改 → `TagChecksum`/`CommitChecksum`；
- 畸形魔数/类型/块大小（0、512、768、131072 等）/`s_maxlen=0`/`s_first>=s_maxlen`/
  `s_start` 越界；
- 特征位组合：CSUM_V2+V3 互斥、CSUM_V2 单独、缺 CSUM_V3/64BIT、未知位、
  FAST_COMMIT、错误 checksum type；
- 目标块等于 `fs_total_blocks` 的 off-by-one、命中显式保护区与默认引导块、命中
  日志物理区间及半开区间边界；
- 畸形 `r_count`（<16、>blocksize、记录非 8 字节对齐）拒绝；
- 事务序号倒退、commit/revoke 序号不一致、描述符魔数损坏、镜像截断/短读；
- `default_ext4_protected_ranges()` 对 1k/4k 块与稀疏超级块组的计算；
- ASan+UBSan 下全部测试通过；另有 5 万次随机/变异输入模糊扫描无越界（开发期验证）。
