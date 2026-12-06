# virtio-iommu 内存隔离组件（纯标准库 C++17）

面向支持虚拟设备热插拔的 VMM 内存隔离层，落地 virtio-iommu 规范的控制请求
处理（ATTACH / DETACH / MAP / UNMAP，另含 SYNC）与 DMA 地址翻译内核。
仅使用 C++17 标准库，无第三方依赖。

## 目录结构

- `include/virtio_iommu/types.hpp`：规范线协议常量（状态码、请求类型、
  `READ/WRITE/MMIO` 标志位）、`Mapping`、翻译结果与 `page_size_mask` 派生逻辑。
- `include/virtio_iommu/interval_tree.hpp`：单域独立的有序、互不重叠 IOVA
  区间树（`std::map` 按 `virt_start` 排序，提供包含/重叠查询与整段解绑）。
- `include/virtio_iommu/controller.hpp`、`src/controller.cpp`：
  `IommuController` —— endpoint、domain、映射树与 DMA 翻译内核。
- `include/virtio_iommu/wire.hpp`、`src/wire.cpp`：小端 virtio-iommu 控制队列
  报文编解码与原始请求分派。
- `tests/test_framework.hpp`、`tests/test_virtio_iommu.cpp`：零依赖单元测试
  （8 个用例、251 项断言），覆盖任务要求的四个核心场景。
- `examples/quickstart.cpp`：公共 API 用法示例（同时作为 CTest 用例）。
- `CMakeLists.txt`：静态库 `virtio_iommu`、测试可执行文件与 CTest 注册。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
# 或直接运行：
./build/virtio_iommu_tests
./build/virtio_iommu_example
```

也可不依赖 CMake 直接编译：

```sh
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Iinclude \
    tests/test_virtio_iommu.cpp src/controller.cpp src/wire.cpp \
    -o "$TMPDIR/virtio_iommu_tests" && "$TMPDIR/virtio_iommu_tests"
```

## 模型与语义

### 标识与线协议常量

状态码严格采用 virtio-iommu 线值：`VIRTIO_IOMMU_S_OK=0x00`、
`S_INVAL=0x02`、`S_NOMEM=0x03`、`S_NOTFOUND=0x04`、`S_BUSY=0x05`、
`S_RANGE=0x06`。MAP 标志位与现行规范/crosvm 一致：
`VIRTIO_IOMMU_MAP_F_READ=1`、`WRITE=2`、`MMIO=4`，已知掩码 `0x7`；
ATTACH 标志 `VIRTIO_IOMMU_ATTACH_F_BYPASS=1`。

区间端点为闭区间 `[virt_start, virt_end]`（`virt_end` 是最后一个可寻址
IOVA 字节，与规范中驱动填写 `iova + size - 1` 一致），映射物理起点为
`phys_start`，区间内地址翻译为 `phys_start + (iova - virt_start)`。

### page_size_mask

采用规范的配置位图语义：第 N 位置位表示支持 `2^N` 字节页；最低置位位定义
强制映射粒度（默认 `1<<12` => 4 KiB）。MAP 校验 `virt_start`、`phys_start`
按粒度对齐，且 `(virt_end + 1)` 按粒度对齐（区间长度为粒度整数倍）。
控制器持有全局 `page_size_mask`，新建域继承并可被全局 setter 同步到既有域；
`Domain::set_page_size_mask` 允许单域覆盖。

### ATTACH / DETACH 与单点归属

- 每个 endpoint 至多归属一个 domain；ATTACH 隐式创建目标域。
- 重复 ATTACH 到同一域为幂等成功（BYPASS 标志会置位域的 bypass）。
- ATTACH 到新域时先回收旧关联再建立新关联（切换），保证单归属不变量；
  旧域的映射树按域作用域保留（映射属于 domain，可被重放/共享）。
- 未知 ATTACH 标志位返回 `S_INVAL`；DETACH 要求 endpoint 当前确实归属所给
  domain，否则 `S_NOTFOUND`。`remove_endpoint` 用于热拔插回收端点记录，
  `destroy_domain` 回收域及其区间树并解除相关端点归属。

### MAP 校验与状态码映射

| 违规情形 | 状态 |
| --- | --- |
| domain 不存在 | `VIRTIO_IOMMU_S_NOTFOUND` |
| 携带未知标志位（超出 READ/WRITE/MMIO 掩码） | `S_INVAL` |
| `virt_start > virt_end` | `S_INVAL` |
| 对齐不满足 page_size_mask 粒度 | `S_RANGE` |
| 物理地址范围 `phys_start + (virt_end-virt_start)` 溢出 u64 | `S_RANGE` |
| 与域内任意现有区间重叠（含闭端点相交） | `S_RANGE` |

所有校验通过后才插入区间树；`std::bad_alloc` 降级为 `S_NOMEM`。

### UNMAP 整段解绑约束

`unmap` 先收集请求区间触及的全部已有映射，然后要求每个被触及的映射都被
请求区间完整覆盖（`mapping.virt_start >= req.start` 且
`mapping.virt_end <= req.end`）。若任一映射仅被切中中间或局部，整体拒绝并
返回 `S_RANGE`，且不删除任何节点——操作原子，绝不产生碎片孤岛。全部满足时
一次性删除所有整段映射并返回 `S_OK`（返回删除段数）；请求未触及任何映射
时为幂等空操作 `S_OK`；domain 缺失返回 `S_NOTFOUND`，区间倒置返回
`S_INVAL`。

### bypass 权限边界与 DMA 翻译

- 域 `bypass=true`（ATTACH 带 `VIRTIO_IOMMU_ATTACH_F_BYPASS` 或显式配置）
  时，翻译内核不查区间树、不做 READ/WRITE 权限校验，DMA 地址恒等映射为
  物理地址（规范的 bypass mode）。
- 受保护域按区间匹配并严格校验权限：读访问需要 `READ`，写访问需要 `WRITE`；
  不匹配返回 `FaultReason::PermissionDenied`，无覆盖返回
  `FaultReason::Unmapped`。MMIO 标志随翻译结果透出（`is_mmio`）。
- `translate` 翻译单个地址；`translate_dma(iova, size, access)` 遍历整个
  DMA 跨度，逐段校验覆盖与权限，返回一个或多个连续翻译段（跨页/跨映射的
  scatter-gather），失败时给出首个不可翻译字节地址，可精确覆盖“跨页 DMA
  跨入未映射页/只读页”的故障场景。

### 线协议层

`wire.hpp` 提供与规范布局一致的小端编解码（ATTACH 20B、DETACH 20B、
MAP 40B、UNMAP 28B、SYNC 20B、响应尾 4B），`dispatch_wire` 直接驱动
`IommuController`；截断报文、未知请求类型返回 `S_INVAL`。

## 测试覆盖

`tests/test_virtio_iommu.cpp` 中的用例：

1. `spec_wire_constants_match`：线值与标志位常量。
2. `attach_detach_switch_and_reclamation`：幂等 ATTACH、跨域切换、
   DETACH 校验、热拔插/域销毁回收。
3. `map_validation_matrix`：未知域/标志、区间倒置、对齐、长度、物理溢出、
   2 MiB/多页掩码、MMIO 记录。
4. `overlapping_mappings_are_rejected`：字节级区间树重叠矩阵与页级重叠矩阵，
   以及相邻区间合法。
5. `partial_unmap_is_rejected_without_fragments`：中间/边缘/字节级局部解绑
   全部 `S_RANGE` 且树不变；整段与跨多段成功解绑。
6. `bypass_permission_boundary`：bypass 恒等直通与免权限、受保护域
   READ/WRITE/MMIO 边界、端点跨域切换后边界随之改变。
7. `cross_page_dma_translation_failure`：跨页落入未映射页故障地址、单区间
   跨页成功、双邻接映射散列分段、跨页权限故障、u64 跨度溢出。
8. `wire_codec_end_to_end`：原始字节请求全流程、错误状态字节与报文防御。

在本机使用 Apple Clang 21 以
`-std=c++17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
-Werror` 直接编译全部翻译单元均无警告，CTest 全部通过。
