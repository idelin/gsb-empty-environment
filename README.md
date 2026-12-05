# zstd_audit — RFC 8878 解析前内存安全审计库

边界安全代理在解压外来 `.zst` 归档**之前**调用本库，对帧流做纯解析、
不落地解压的内存安全审计。库为**纯 C++17、零外部依赖**的静态库，所有
读取均带边界检查，不按声明长度分配解压缓冲区，因此畸形/恶意帧不会触发
越界读、整数回绕或内存炸弹分配。

检测顺序与 RFC 8878 一致，对每个问题给出稳定错误码、**帧号、块号与绝对
偏移**，并输出逐帧/逐块/逐表的结构化报告。

## 检测覆盖

- **帧流与魔数**：标准帧魔数 `0xFD2FB528`（线上小端 `28 B5 2F FD`）；
  Skippable 帧魔数区间 `0x184D2A50–0x184D2A5F`。非法魔数拒绝并定位偏移。
- **Skippable 帧**：`magic + length` 的 64 位无符号累加使用溢出检查
  （`checked_add_u64`），拦截偏移回绕；声明长度超出缓冲区尾部判尾截断。
- **Frame_Header_Descriptor**：按 LSB 位打包解析 `FCS_Flag`、
  `Single_Segment`、Unused/Reserved 位、`Content_Checksum`、
  `Dictionary_ID_flag`（0/1/2/4 字节）；保留位（bit3）与未用位（bit4，
  策略可关）走私均拦截；字典 ID / FCS 字段截断可报。
- **内容长度与窗口**：实现 FCS 四种编码（单段 `FCS_Flag=0` 的 1 字节、
  u16+256、u32、u64）；`Window_Descriptor` 按
  `Window_Size = (1<<(Log+10)) + Base*(1<<(Log+7))` 换算，超过策略上限
  （默认 1 GiB）判内存炸弹；FCS 超过 `max_content_bytes`（默认 4 GiB）
  同样拦截；单段帧 FCS 与 Raw/RLE 块声明长度求和不一致判尺寸冲突。
- **块头与块载荷**：3 字节 `Block_Header` 解析 `Last_Block / Block_Type /
  Block_Size(21 bit, 上限 `0x1FFFFF`)`；保留块类型（3）拒绝；按类型正确
  计算线上载荷长度——Raw/Compressed 为 `Block_Size` 字节，**RLE 块线上
  只有 1 个重复字节**（`Block_Size` 是解压长度）——并校验载荷不越界。
- **Literals_Section**：完整解析 Raw/RLE/Compressed/Treeless 四种类型与
  1/2/3/5 字节尺寸头（含 2/2/10/10、2/2/14/14、2/2/18/18 位打包）；
  Compressed/Treeless 的 `Compressed_Size` 含 Huffman 表描述，据此定位
  Sequences 段；4 流 Jump_Table（6 字节 = 3×u16，第 4 流推导）做截断与
  尺寸一致性校验。
- **Huffman 权重表**：
  - `headerByte >= 128` 的 4-bit 直权重：解出权重后按参考实现的 Kraft
    不变量校验——显式权重贡献 `Σ 2^(w-1)`，末符号权重隐式，余量必须是
    2 的幂；同时校验权重/表日志上限与符号数量（≤256）。
  - `headerByte < 128` 的 FSE 压缩权重系列：解析内嵌 FSE 分布表
    （精度、概率和、符号界）并校验系列长度不越界。
  - Treeless 块在本帧无先前 Compressed_Literals 表时判
    `TreelessWithoutPreviousTable`（跨块 Huffman 表继承）。
- **Sequences_Section**：解析变长 `Number_of_Sequences` 与
  `Symbol_Compression_Modes`（LL/OF/ML 各 2 bit，低 2 保留位必须为 0）；
  对 LL/OF/ML 三类 FSE 表分别校验：
  - Accuracy_Log = 低 4 位 + 5，并执行类型上限（LL/ML ≤ 9、OF ≤ 8）；
  - 完整实现 FSE NCount 解码状态机，含自适应位宽、`previous0` 零串
    2-bit 重复编码与 `-1` 低概率标记；
  - 概率绝对值之和必须等于 `2^Accuracy_Log`，至少 2 个非零符号，符号
    索引不得超过 LL=35 / OF=30 / ML=52；
  - `Repeat_Mode` 跨块继承：本帧先前没有对应 FSE 表时判
    `RepeatWithoutPreviousTable`。
- **截断/越界**：所有位流/表/字段读取经 `Cursor` 与 `BitReader` 边界检查，
  截断返回专门错误码，绝不越界读。

合规帧（包括参考 zstd 1.5.x 生成的多种真实帧）返回 `accepted=true` 并
回报每帧号与起止偏移；违规帧 `accepted=false`，`Report.findings` 携带
全部命中的 `Code`、帧/块号与偏移。

## 目录结构

```
include/zstd_audit/zstd_audit.hpp   # 公共 C++17 API（Report/Options/Code）
src/zstd_audit_internal.hpp         # 边界 Cursor / LSB BitReader / 内部接口
src/audit.cpp                       # 帧流扫描、FHD/Window/FCS、公共入口、报告
src/block_audit.cpp                 # 块分发、Literals、Sequences 与继承状态
src/fse_audit.cpp                   # FSE NCount 表解析与概率/精度/符号校验
src/huffman_audit.cpp               # Huffman 权重表与 Kraft 校验
app/zstd_audit_cli.cpp              # 命令行审计器 zstd-audit-cli
tests/test_framework.hpp           # 零依赖迷你测试框架
tests/sample_builder.hpp           # 手工帧/块构造与变异工具
tests/test_benign.cpp              # 双类样本之“合规类”
tests/test_malicious.cpp           # 双类样本之“恶意/攻击类”
tests/generated_fixtures.hpp       # 由 Node+内置 zstd 生成的 14 个真实帧
tests/test_vectors.hpp             # 生成的合成 FSE 表向量
tests/fixtures/*.zst               # 同一批真实帧的原始文件（供 CLI 手工验证）
tools/gen_fixtures.mjs            # 重新生成真实样本（Node >= 22.15，仅开发用）
tools/gen_test_vectors.mjs         # 重新生成 FSE 测试向量（含往返自检）
```

## 构建与测试

需要支持 C++17 的编译器（Apple clang / GCC / Clang 均可）与 CMake ≥ 3.16；
库本身无任何第三方依赖。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

产物：

- `libzstd_audit.a`：可导入的静态检测库，公开头文件 `include/zstd_audit/zstd_audit.hpp`；
- `zstd-audit-cli`：文件审计命令行；
- `zstd_audit_tests`：27 个双类样本单元测试（`ctest` 注册为 `zstd_audit_unit`）。

精简 Command Line Tools 环境下若 `/usr/bin/ar` 是失效的 xcrun 垫片，
CMake 会自动改用 `/Library/Developer/CommandLineTools/usr/bin/ar`。

命令行用法：

```bash
./build/zstd-audit-cli [--max-window <bytes>] [--max-content <bytes>] \
    [--allow-unused-bit] file.zst [more.zst ...]
# 全部合规退出码 0；发现问题退出码 1；用法/IO 错误退出码 2
```

## 作为库集成（边界代理）

```cpp
#include "zstd_audit/zstd_audit.hpp"

zstd_audit::Options options;                 // 可调整内存炸弹策略上限
zstd_audit::Report report = zstd_audit::audit(buffer.data(), buffer.size(), options);
// 或 zstd_audit::audit_file(path, options)

if (!report.accepted) {
    for (const auto& f : report.findings) {
        // f.code / f.frame / f.block / f.offset / f.detail
        reject_or_quarantine(f);
    }
}
// 仅当 report.accepted 后才允许进入解压管线
```

也可直接使用 `report.describe()` 得到人类可读的帧号、偏移、表参数与命中
原因（CLI 即基于此输出）。

## 样本与验证

- **合规类（benign）**：`tools/gen_fixtures.mjs` 用 Node 内置的参考
  Zstandard 编解码器（libzstd 1.5.x）生成 14 个真实 RFC 8878 帧并在生成时
  做解压往返校验，覆盖空帧、Raw、RLE 多块（500 KB 常量 → 128 KiB 分块）、
  高压缩文本/源码、4 流 Huffman（sf=1/sf=2）、FSE 序列表（含 `previous0`
  零串与 `-1` 计数、log 9/8 上限）、Treeless 跨块继承、内容校验和、强制
  Window_Descriptor、Skippable 帧与多帧拼接。测试要求全部零误报。
- **恶意类（malicious）**：在 C++ 内手工构造/变异攻击向量，覆盖坏魔数、
  截断魔数/尾截断、跳帧长度、保留位走私、窗口/FCS 内存炸弹、单段尺寸冲突、
  保留块类型、Raw/RLE 载荷截断、Kraft 破坏、Huffman 表截断、FSE 精度越界、
  概率和不符、Repeat 孤表、模式保留位、Treeless 孤表、坏 FSE 表、
  多帧中第二帧坏魔数的帧号/偏移回报，以及对全部真实样本的确定性变异
  扫描（约 500 次变异）不崩溃。
- **健壮性**：测试套件在 `-fsanitize=address,undefined` 下 27/27 通过；
  另以 14 个真实帧为种子做 20 万次随机变异/纯随机模糊（ASan+UBSan），
  无越界、无未定义行为。

重新生成嵌入样本需要 Node.js ≥ 22.15（内置 `zlib.zstdCompressSync`）：

```bash
node tools/gen_fixtures.mjs
node tools/gen_test_vectors.mjs
```

CMake 构建与测试不依赖 Node；生成的头文件已入库于工作区。
