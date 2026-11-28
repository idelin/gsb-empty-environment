# VirtIO 1.2 Packed Virtqueue

一个零外部依赖、header-only 的 C++17 Packed Virtqueue 双端实现，覆盖
VirtIO 1.2 §2.8 的 Driver 与 Device 数据面：

- 16 字节 `virtq_desc`（`addr` / `len` / `id` / `flags`）和 4 字节
  `virtq_event_suppress`，布局与静态断言见
  `include/virtio/packed_virtqueue.hpp`。
- 支持任意 `1..32768` 的队列深度，不要求 2 的幂；已验证 `N = 7`、
  `N = 13` 的多轮 Wrap Counter 翻转。
- Driver 多段 SG 链提交、链首标志最后发布、头/尾跨越环边界。
- Driver 自动 `INDIRECT` 封装：段数超过阈值，或线性链放不下但仍有
  一个空槽时，生成 16 字节对齐的间接表。
- Driver 支持乱序 Used 回收；按 Used 头描述符的 `id` 找回请求，归还
  全部关联 SG 元数据和原链占用的槽位。
- Device 严格按自身 Wrap Counter 解析线性链与间接表，乱序写回 Used，
  按请求原链跨度推进 Used 游标并在绕环时翻转 `used_wrap_counter`。
- 完整实现 `RING_EVENT_FLAGS_ENABLE` / `DISABLE` / `DESC`，包括
  `desc_event_off`、`desc_event_wrap` 和一次性跨多槽/整圈的比较。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

测试目标继承 `-Wall -Wextra -Wconversion -Werror`。

## 快速使用

```cpp
#include "virtio/packed_virtqueue.hpp"

#include <array>
#include <cstdint>

namespace vp = virtio::packed;

int main() {
    vp::DriverConfig config;
    config.indirect_threshold = 4;
    vp::PackedVirtqueue queue(7, config);

    constexpr std::uint32_t kPayloadSize = 64;
    std::array<std::uint8_t, kPayloadSize> request{};
    std::array<std::uint8_t, kPayloadSize> response{};
    const std::uint64_t request_addr =
        reinterpret_cast<std::uint64_t>(request.data());
    const std::uint64_t response_addr =
        reinterpret_cast<std::uint64_t>(response.data());

    const vp::SubmitResult submitted = queue.driver().submit(
        1, {{request_addr, kPayloadSize, false},
            {response_addr, kPayloadSize, true}});
    if (!submitted) {
        return 1;
    }

    auto request_view = queue.device().pop();
    if (!request_view) {
        return 2;
    }
    request_view->write(0, response.data(), kPayloadSize);
    queue.device().complete(request_view->id, kPayloadSize);

    auto completion = queue.driver().poll_used();
    return completion && completion->id == 1 ? 0 : 3;
}
```

`SgBuffer::addr` 被视为共享地址空间中的地址。同一进程内可直接把指针
转换为 `std::uint64_t`；若 Driver/Device 位于不同地址空间，则需要在
调用前后自行完成地址转换/映射。内部间接表也使用这一约定。

## 双端拆分与外部内存

`PackedVirtqueue` 便于单进程测试和嵌入。需要自行管理三块共享内存时，
用 `PackedRingView` 分别构造 `PackedDriver` 和 `PackedDevice`：

```cpp
vp::PackedRingView view{ring_size, descriptors, driver_event, device_event};
vp::PackedDriver driver(view);
vp::PackedDevice device(view);
```

事件结构的方向遵循规范：

- `driver_event` 位于 Driver Area，由 Driver 写入，Device 读取，用于
  抑制 Device 发给 Driver 的中断。
- `device_event` 位于 Device Area，由 Device 写入，Driver 读取，用于
  抑制 Driver 发给 Device 的 kick。

`RING_EVENT_FLAGS_DESC` 的触发区间是半开区间
`[old_position, old_position + advanced_slots)`，因此目标描述符所在槽被
消费后触发；目标恰好等于新游标时不会提前触发。该比较能正确处理
`desc_event_wrap` 与队列尾部的翻转，也能处理单次提交/完成整圈 `N`
个槽位的情况。

## 并发发布顺序

Descriptor 的普通字段和间接表先写，链首 `flags` 最后通过 release
store 发布；Device 以 acquire load 读取标志后再解析链。Device 完成时
先写 `id` / `len`，再以 release store 写 `USED` 标志；Driver 通过
acquire load 观察完成状态。元数据状态保存在各端对象内部，因此同一个
`PackedDriver` / `PackedDevice` 实例不应被多线程同时调用。
