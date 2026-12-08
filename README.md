# Dynamic Resolution RGB Image Packing

C++17 纯标准库实现的动态分辨率图像装箱与 RGB HWC → CHW 通道重排组件，由 CMake 构建为静态库、CTest 正确性套件和性能验收程序。

## 能力

- 将数百张宽高差异较大的 RGB 图像确定性排布到固定逻辑宽度的连续画布。
- 使用 4 种排序、3 种矩形选择策略和 3 种 Guillotine 切分策略，共评估 36 个候选布局并选择画布高度最小者。
- 输出 `CHW` 三平面 `uint8_t` 数据；每个通道平面的行步长按 `row_alignment_bytes` 向上对齐，默认 64 bytes。
- 画布整体零初始化；所有未被图像像素覆盖的间隙和行尾填充均为零，测试与基准会逐区间校验。
- HWC 交错像素转换为三个连续 CHW 平面；热循环采用对向量化友好的简洁通道写入，并可用标准库 `<thread>` 按图像区间并行搬运。
- 空批次返回成功的 `EmptyBatch` 空结果；零尺寸、空指针、宽高超限、高度上限和整数溢出均返回明确状态，不产生半成品画布。

## 构建与验证

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/packing_benchmark --check
```

常用基准参数：

```sh
./build/packing_benchmark --images 384 --iterations 7 --threads 0 --check
```

`--threads 0` 表示使用 `std::thread::hardware_concurrency()`；`1` 表示单线程确定性搬运。CTest 中的 `packing_correctness` 覆盖精确像素、CHW 布局、零填充、64-byte 对齐、空批、拒收、无重叠、多线程校验和及多种子利用率；`packing_benchmark_acceptance` 执行性能与利用率门禁。

## 嵌入接口

```cpp
#include "gsb/image_packing.hpp"

gsb::image_packing::PackingConfig config;
config.canvas_width = 1024;
config.row_alignment_bytes = 64;
config.max_canvas_height = 0; // 0 表示不限制动态画布高度
config.copy_threads = 0;      // 0 = 自动并发；1 = 单线程

std::vector<gsb::image_packing::ImageView> views;
for (const auto& image : images) {
  views.push_back({
      image.width,
      image.height,
      image.rgb_hwc.data(),
      0 // 0 表示紧密 HWC 行，stride = width * 3
  });
}

gsb::image_packing::PackedCanvas canvas =
    gsb::image_packing::pack_rgb_batch(views, config);

if (!canvas.successful()) {
  // canvas.status / canvas.message 描述 ImageTooWide、ImageTooTall 等原因
}

const std::uint8_t* red = canvas.channel_data(0);
const std::uint8_t* green = canvas.channel_data(1);
const std::uint8_t* blue = canvas.channel_data(2);

// 每个通道平面大小为 canvas.plane_stride_bytes；
// 第 y 行起点为 plane + y * canvas.row_stride_bytes。
```

也可以直接传入 `std::vector<gsb::image_packing::Image>` 自有像素缓冲，或调用 `plan_rgb_packing` 只获取布局。需要异常风格时使用 `pack_rgb_batch_or_throw`。

## 内存布局

```text
chw_rgb:
  [ R plane: canvas_height * row_stride_bytes ]
  [ G plane: canvas_height * row_stride_bytes ]
  [ B plane: canvas_height * row_stride_bytes ]

row_stride_bytes = align_up(canvas_width, row_alignment_bytes)
plane_stride_bytes = row_stride_bytes * canvas_height
total_bytes = 3 * plane_stride_bytes
```

图像在画布中的位置由 `PackedCanvas::placements` 给出；`Placement::image_index` 对应输入图像下标。`area_utilization` 使用 `sum(width * height) / (canvas_width * canvas_height)`，`stride_utilization` 计入对齐行尾。

## 验收结果

在 Apple M1 Pro、Clang 21、Release `-O3` 的确定性 384 张宽高差异批次上，默认种子的一次最终运行结果为：

- 优化画布高度：68,913；`area_utilization = 0.9548`，高于 88% 门槛。
- `row_stride_bytes = 1024`，满足 64-byte 对齐。
- 直接朴素行摆 + HWC 三重标量嵌套参照中位耗时：666.525 ms。
- 本组件规划、清零、CHW 重排与搬运中位耗时：16.584 ms。
- 测得加速比：`40.19x`，高于 16x 门槛。
- RGB 校验和、朴素参照校验和、逐区间零填充和对齐检查均通过；`ctest` 全部通过。

性能数值随机器负载和编译选项变化；`packing_benchmark --check` 会在当前环境重新测量并以退出码表示是否满足 `speedup >= 16`、`area_utilization >= 0.88` 与正确性条件。
