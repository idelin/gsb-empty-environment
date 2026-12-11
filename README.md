# RTCM 3.x 流式差分审计解码库

纯 C++20 / 标准库实现，无外部依赖。库按字节增量消费 RTCM 3.x 帧，可跨任意分片识别
`0xD3` 前导、6 位零保留位、10 位载荷长度和 CRC-24Q，并在坏帧后从下一个合法前导恢复。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

目标：

- `rtcm_stream`：静态库，公开头文件为 `include/rtcm/decoder.hpp`
- `rtcm_audit`：JSON Lines 审计工具，读取文件或 stdin
- `rtcm_stream_tests`：分片等价、错误恢复、位域边界测试
- `rtcm_stream_bench`：单核吞吐基准

## 快速使用

```cpp
#include <rtcm/decoder.hpp>

rtcm::Decoder decoder([](const rtcm::Event& event) {
  if (event.kind == rtcm::EventKind::CrcMismatch) {
    // event.offset / event.expected_crc / event.actual_crc
    return;
  }
  if (event.kind == rtcm::EventKind::Message) {
    if (const auto* station =
            std::get_if<rtcm::StationCoordinates>(&event.data)) {
      // station->ecef_x_m, station->ecef_y_m, station->ecef_z_m ...
    }
  }
});

decoder.feed(std::span<const std::uint8_t>(chunk1));
decoder.feed(std::span<const std::uint8_t>(chunk2));
decoder.finish();  // 在这里区分空流、尾随噪声与截断帧
```

`feed()` 不保留输入引用，不要求分片、帧或载荷按字节对齐。回调同步执行；库内部最多只
保留 1029 字节候选帧，不会随流长度增长。

## 事件语义

- `EmptyStream`：在 `finish()` 时从未收到任何字节。
- `ZeroLengthFrame`：CRC 正确的 `D3 00 00 ...` 零载荷帧。
- `TruncatedFrame`：`finish()` 时存在合法前导但头部或帧体不完整；同时尽量从后续字节中恢复完整帧。
- `ReservedBitsNonZero`：帧头 6 位保留位或 MSM 头 7 位保留位非零。
- `CrcMismatch`：CRC 字段位置、实际 CRC 和重算 CRC。
- `FieldOutOfBounds`：载荷长度不足以容纳指定字段，给出字段名、绝对/相对位偏移和所需位数。
- `Message`：CRC 通过后的已知报文或未知报文摘要。

所有偏移均为零基；`offset` 是绝对字节偏移，`bit_offset` 是从首字节 MSB 开始的绝对位偏移。
`frame_offset` 指向该帧 `0xD3` 前导字节。

## 解码范围

- `1005` / `1006`：38 位补码 ECEF-X/Y/Z、ITRF 指示、GNSS 指示、单接收机振荡器指示、1006 天线高。
- `1004`：GPS L1/L2 扩展 RTK 观测，L1/L2 伪距、相位差、锁定时间、模糊度和 CNR。
- `1012`：GLONASS L1/L2 扩展 RTK 观测，含频点号与 L2 伪距差。
- `MSM4` / `MSM5` / `MSM6` / `MSM7`：`107x` 到 `113x`，动态卫星掩码、32 位信号掩码、
  `Nsat*Nsig <= 64` 单元掩码，以及卫星字段数组/活动单元字段数组。MSM4 与 MSM7 是主要
  目标，MSM5/6 复用同一布局逻辑。
- 其他报文：CRC 通过后输出 `UnknownSummary`（报文号、载荷长度、CRC、前 16 字节摘要）。

MSM 掩码按传输顺序处理：卫星掩码最高位对应 PRN 1，信号掩码最高位对应 signal ID 1；
单元掩码先按卫星后按信号排列，`cell_mask` 保留原始掩码位，`cell_mask_width` 给出原始宽度。
MSM 卫星数据按字段数组排列，不是按单颗卫星对象连续排列。

数值同时暴露原始整数与常用物理量：

- MSM4 伪距：`(DF397 + DF398/1024 + DF400*2^-24) * 299792.458 m`
- MSM4 相位：`(DF397 + DF398/1024 + DF401*2^-29) * 299792.458 m`
- MSM7 伪距：`(DF397 + DF398/1024 + DF405*2^-29) * 299792.458 m`
- MSM7 相位：`(DF397 + DF398/1024 + DF406*2^-31) * 299792.458 m`
- 1004 相位差分辨率为 `0.0001 m`；1012 相位差分辨率为 `0.0005 m`

哨兵值和补码字段均保留原始值；对应 `valid` 标志由解码器给出。

## 资源与性能

库内固定状态约为 1 KiB 帧缓冲与 3 KiB CRC 切片表，无按流长度增长的容器。默认不分配
事件队列，事件数据上限由固定数组约束，常驻内存远低于 16 MiB。

Apple Silicon 本机 Release 构建、单核、重复 1006 帧（每帧 27 字节，含每帧回调）实测：

```text
bytes=1073741824 events=39768216 seconds=1.32 throughput_MB_s=778.66
```

基准可用 `./build/rtcm_stream_bench 1024` 运行；CRC 子基准为
`./build/rtcm_stream_bench 1024 crc`，本机多次运行约 557–779 MB/s，CRC 子基准约
741 MB/s。数字依 CPU/编译环境变化，测试程序以 320 MB/s 作为默认验收线。

## 审计工具

```sh
./build/rtcm_audit stream.rtcm
cat stream.rtcm | ./build/rtcm_audit --chunk 37
```

每条事件输出一个 JSON 对象。`--chunk` 可用来验证不同输入切分下的事件序列完全一致。
