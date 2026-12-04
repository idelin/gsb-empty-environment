# hevc_guard — HEVC/H.265 Annex-B 静态安全检测库

面向流媒体安全网关的**零外部依赖、纯 C++17** 离线静态分析库。它解析
ITU-T H.265（HEVC）Annex-B 原始比特流，在 NALU/RBSP 层与 SPS/PPS/Slice
Header 语义层审计畸形与攻击构造，输出结构化漏洞告警（机器可读 JSON 与
人类可读文本）。解析管线全部采用边界检查，恶意输入只会产生 `Finding`，
不会触发越界读写或整数移位溢出。

## 能力概览

- **Annex-B 分帧**：识别 3 字节 `00 00 01` 与 4 字节 `00 00 00 01` 起始码；
  扫描器优先匹配 4 字节前缀。
- **NALU 头（2 字节大端）**：解码并校验 `forbidden_zero_bit == 0`、
  `nal_unit_type`（0..63，识别保留类型）、`nuh_layer_id`（6 bit）、
  `nuh_temporal_id_plus1 != 0`。
- **RBSP / 防竞争（Emulation Prevention）**：逐标记剥离 `00 00 03` 中的
  `0x03`；审计每个 `00 00 03` 后随字节必须属于 `{0x00..0x03}`，否则报
  `IllegalEmulationPrevention`；剥离后的 RBSP 若含裸起始码报
  `BareStartCodeInRbsp`（正确处理长零运行中的链式 EP 标记）。
- **指数哥伦布读取器**：`ue(v)`/`se(v)` 前导零超过 31 即报
  `ExpGolombOverflow`（杜绝 `1 << zeros` 32 位溢出）；任何越界读取报
  `BitstreamOverrun`。
- **SPS（type 33）**：
  - `sps_id ∈ [0,15]`、`sps_max_sub_layers_minus1 ∈ [0,6]`、
    `chroma_format_idc ∈ [0,3]`；
  - 宽高非零且为 `MinCbSizeY = 1 << (3 + log2_min_luma_coding_block_size_minus3)`
    的倍数；据此计算 CTB 网格 `PicWidthInCtbs/PicHeightInCtbs/PicSizeInCtbs`；
  - `sps_bit_depth_*_minus8 <= 8`；
  - `scaling_list_data()`：`scaling_list_pred_matrix_id_delta` 回溯矩阵
    索引不得越出同 `sizeId` 矩阵组（`refMatrixId = matrixId - delta >= 0`）；
    每个 `scaling_list_delta_coef` / DC 系数必须在 `[-128,127]`；
  - `st_ref_pic_set()`：`sps_num_short_term_ref_pic_sets <= 64`；
    单个 RPS 的 `num_negative_pics + num_positive_pics` 不得超过 SPS 声明的
    DPB 缓冲上限 `sps_max_dec_pic_buffering_minus1[maxSub]+1`；
    切片内联 RPS 的 `delta_idx_minus1` 与切片头 `short_term_ref_pic_set_idx`
    必须落在 SPS RPS 数组范围内（`InvalidRefRpsIndex`）。
- **PPS（type 34）**：`pps_id ∈ [0,63]`；`pps_seq_parameter_set_id` 必须引用
  已解析的 SPS（`DanglingSpsReference`）；Tile 网格列/行数量及非均匀
  `column_width_minus1+1` / `row_height_minus1+1` 累加和不得超过图像 CTB
  尺寸（`TileGridOverflow`）；`init_qp_minus26 ∈ [-26,25]`（对应 QP_Y 0..51）。
- **Slice Header（type 0..21）**：`slice_pic_parameter_set_id` 必须存在于
  PPS 表（`DanglingPpsReference`），并经 PPS 找到 SPS；非首切片的
  `slice_segment_address` 必须 `< PicSizeInCtbsY`（`SliceAddressOutOfRange`）；
  遍历到 RPS 交叉索引并校验 `short_term_ref_pic_set_idx`。

## 目录结构

```
include/hevc_guard/hevc_guard.hpp   公共 API（Analyzer / AnalysisResult / Finding）
src/                                 库实现（位读取器、NALU/RBSP、SPS/PPS/Slice）
tests/                               内置极简测试框架 + 41 个用例 + 流构造器
tools/hevcguard_cli.cpp              命令行宿主（文本 / --json）
tools/gen_samples.cpp                生成 16 个合法/攻击样例流
examples/embed_example.cpp           嵌入式调用示例
samples/                             预生成的样例 Annex-B 流（可直接喂给 CLI）
CMakeLists.txt                       静态库 + 测试 + 工具 + 安装规则
```

## 构建与测试

要求 C++17 编译器（Apple Clang / GCC / Clang）与 CMake ≥ 3.16，无第三方依赖。

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可直接运行测试二进制：`./build/hevc_guard_tests`（41 个用例全部通过）。

常用选项：`-DHEVC_GUARD_BUILD_TESTS=OFF`、`-DHEVC_GUARD_BUILD_TOOLS=OFF`、
`-DHEVC_GUARD_BUILD_EXAMPLES=OFF`。

## 命令行使用

```bash
./build/hevcguard samples/01_legal_sps_pps_idr.h265        # 合法流，退出码 0
./build/hevcguard --json samples/07_tile_overflow.h265      # 结构化 JSON
cat stream.h265 | ./build/hevcguard -                       # 从 stdin 读取
./build/gen_samples build/samples                            # 重新生成样例
```

存在 Error 级告警时 CLI 退出码为 1，便于网关/CI 直接做门禁。

## 库嵌入

```cpp
#include "hevc_guard/hevc_guard.hpp"

hevc_guard::Analyzer analyzer;                 // 无状态，可复用/跨线程调用
auto result = analyzer.analyze(dataPtr, size); // 或 analyze(vector) / analyzeFile(path)

if (result.has(hevc_guard::FindingCode::ExpGolombOverflow)) { ... }
for (const auto& f : result.findings) {
    // f.codeName / f.severity / f.message / f.naluIndex / f.naluType /
    // f.inputOffset / f.bitOffset / f.location
}
std::string json = result.toJson();           // 结构化输出
```

CMake 消费方式：

```cmake
add_subdirectory(hevc-guard)          # 或 find_package / 安装后 find_package
target_link_libraries(my_gateway PRIVATE hevc_guard::hevc_guard)
```

安装：`cmake --install build --prefix /opt/hevc_guard`
（安装 `libhevc_guard.a` 与 `include/hevc_guard/hevc_guard.hpp`）。

## 测试覆盖的必备场景

| 场景 | 样例 | 期望告警码 |
| --- | --- | --- |
| 合法 SPS+PPS+IDR | `samples/01_legal_sps_pps_idr.h265` | 无告警，`ok()==true` |
| `ue(v)` 超长前导零移位溢出 | `samples/02_ue_overflow.h265` | `ExpGolombOverflow` |
| 非法防竞争字节 `00 00 03 FF` | `samples/03_illegal_emulation_prevention.h265` | `IllegalEmulationPrevention` |
| `st_ref_pic_set` 集合数 65 > 64 | `samples/05_too_many_st_ref_pic_sets.h265` | `TooManyShortTermRefPicSets` |
| RPS 正负参考帧超 DPB 上限 | `samples/06_rps_count_exceeds_dpb.h265` | `RefPicSetCountExceedsDpb` |
| PPS 畸形 Tile 列宽越 CTB | `samples/07_tile_overflow.h265` | `TileGridOverflow` |
| PPS 悬空 SPS 引用 | `samples/09_dangling_sps_reference.h265` | `DanglingSpsReference` |
| Slice 悬空 PPS 引用 | `samples/10_dangling_pps_reference.h265` | `DanglingPpsReference` |
| `slice_segment_address` 越 CTU 总数 | `samples/11_slice_address_overflow.h265` | `SliceAddressOutOfRange` |
| `short_term_ref_pic_set_idx` 越界 | `samples/12_invalid_ref_rps_idx.h265` | `InvalidRefRpsIndex` |
| scaling list 回溯矩阵/系数越界 | `samples/13/14` | `ScalingList*OutOfRange` |
| 合法 scaling list / 合法流 | `samples/15`、`01` | 无 Error |

此外测试包含位读取器码元向量、3/4 字节起始码、NAL 头字段、截断/随机字节
模糊（全部截断点 + 确定性伪随机）不崩溃，以及 ASan/UBSan 干净构建验证。

## 范围与边界

- 本库是**静态语法/交叉引用审计器**，不是完整 HEVC 解码器：只深度解析
  SPS/PPS/Slice Header 中与安全核验相关的语法路径（PTL 仅按语法对齐遍历，
  VPS/AUD/SEI 等仅做 NALU 层识别）。
- 所有数值检查以任务约定的安全边界为准（如 `sps_id 0..15`、RPS 集合 ≤ 64、
  系数 `[-128,127]`）；告警用于网关侧拦截/审计，不替代完整一致性解码。
- 库本身不发起网络访问、不依赖文件系统（`analyzeFile` 为可选便捷入口），
  解析路径不使用异常做控制流；宿主可安全嵌入不可信输入处理流水线。
