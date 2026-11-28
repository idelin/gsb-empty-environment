# libzfsv — OpenZFS Vdev 离线取证验证库

企业级存储安全与取证分析引擎的可嵌入组件：在导入**不可信** OpenZFS 磁盘镜像
（vdev）之前，对 4×256KB Vdev Label 中的 Uberblock 阵列、128 字节 `blkptr_t`
块指针与 Fletcher-4 / SHA-256 校验和进行离线验证，阻断：

- 伪造高 `txg` Uberblock 劫持根对象集（MOS）；
- 同 `txg` 下不同 Label 根指针冲突的分裂/篡改攻击；
- 越界 DVA 读取镜像外内存或回指覆盖 Vdev Label 区；
- 循环引用的 Gang Block / 间接块树导致存储驱动死循环；
- 穿越未来的 `birth_txg` 伪造事务组注入。

零第三方依赖（Fletcher-4 与 SHA-256 均为库内实现），C++17，
`-Wall -Wextra -Wconversion -Werror` 零告警。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build          # 产出静态库 build/libzfsv.a
cd build && ctest --output-on-failure
```

## 快速上手

```cpp
#include "zfsv/zfsv.h"

zfsv::MemoryImage img(std::move(image_bytes));
zfsv::VerifyOptions opts;      // ashift、遍历预算、vdev id 等策略
zfsv::VerifyResult r = zfsv::verify_image(img, opts);
if (r.status != zfsv::Status::Ok) {
    // r.message / r.findings 给出拒绝原因；阻断导入
}
// r.active 为当选 Uberblock（label/slot/txg/rootbp），r.blocks_visited 为审计块数
```

嵌入方可实现 `zfsv::IImage`（`size()` + `read_at()`）接入文件/内存/任意随机读
后端；`zfsv::MemoryImage` 为内置内存实现。

## 验证管线

1. **Uberblock 阵列核验**（`uberblock.h`）：扫描 L0(`0x00000`)/L1(`0x40000`)/L2/L3
   四个 Label 内偏移 `0x20000` 处的 128KB Uberblock 阵列；槽位步长
   `max(1024, 1<<ashift)`（ashift=9 → 128 槽，ashift=12 → 32 槽）。对每个
   `ub_magic == 0x00BAB10C` 的候选验证末尾 40 字节 `zio_eck_t`
   （`zec_magic == 0x210DA7AB10C7A11`），按 OpenZFS `ZIO_CHECKSUM_LABEL` 约定
   将 32 字节 `zec_cksum` 替换为该块**物理字节偏移**（4×uint64 复制）后重算
   小端 Fletcher-4。选举校验合法且 `ub_txg` 最大者；同 `txg` 根指针不一致即
   报 `UberblockConflict`。
2. **`blkptr_t` 按位解析**（`blkptr.h`）：3 组 DVA（`asize`/`grid`/`vdev`/
   `offset`，Gang 位在 offset 字第 63 位）、`prop` 位域（`L`/`P`/`comp`/
   `embedded`/`cksum`/`type`/`lvl`/`dedup`/`byteorder`）、`phys_birth`、
   `birth`、`fill` 与 256 位 `blk_cksum`。
3. **块树递归审计**（`verifier.cpp`）：
   - DVA 物理区间 `0x400000 + offset*512 … +asize*512` 必须落在
     `[0x400000, image_size - 0x80000)` 内，全程 64 位溢出检查；
   - `cksum == 7`（Fletcher-4）/ `8`（SHA-256）的块按 `psize` 重算并逐字比对；
     关键元数据（`lvl > 0` 或 SPA 对象类型）使用 `OFF`/不可验证校验和即拒绝；
   - Gang Block 读取 512 字节 `zio_gbh_phys_t`，校验尾部 `zio_eck_t` 后递归
     3 个子块（层级与父相同）；
   - 已访问 `(vdev, offset)` 集合阻断环路（置 `dedup` 位的合法重复引用除外）；
   - `lvl` 逐层严格递减，`birth_txg` 满足 `子 ≤ 父 ≤ ub_txg`；
   - 遍历块数 / 递归深度预算（`VerifyOptions`）防止 DoS。

## 布局

```
include/zfsv/   公共头文件（types/fletcher/sha256/eck/blkptr/uberblock/image/verifier）
src/            库实现
tests/          自包含测试框架、镜像夹具构造器与 42 个场景测试
```

测试覆盖：合法 Label+Uberblock+两级间接树（Fletcher-4/SHA-256）、伪造高 txg
Uberblock 拒绝、同 txg 冲突根指针拦截、DVA 越界/回绕/覆盖 Label 区、Gang 与
间接块自环、Gang Header 篡改、`birth_txg` 双重单调性、层级跳跃、元数据
`OFF` 校验和拒绝、压缩间接块拒绝、遍历预算与 dedup 重复引用放行等。

## 约定说明

- Label/Gang 校验采用 `ZIO_CHECKSUM_LABEL` 约定：Fletcher-4 计算时将
  `zec_cksum` 字段替换为块物理字节偏移（4 个 uint64 字均填偏移），把校验和
  绑定到盘上的位置。
- 数据块 Fletcher-4 的字节序由 blkptr `byteorder` 位选择（1=小端）。
- 间接块仅在未压缩（`comp == OFF`）时可遍历；压缩间接块报
  `UnsupportedCompression` 而非猜测解压。
