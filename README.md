Android/嵌入式 Linux 存储安全扫描器在挂载不可信 F2FS（Flash-Friendly File System）分区镜像前，需要离线验证双 Superblock、双 Checkpoint（CP）CRC32、Node Address Table（NAT）与 Segment Information Table（SIT）布局，阻断恶意镜像利用伪造 Checkpoint 校验和、元区域重叠、越界块地址或节点链环路触发内核 F2FS 驱动越界读写（历史上高发内核提权漏洞面）。请在当前仓库中实现一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，自行实现 IEEE CRC32，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

1. **双 Superblock（偏移 1024 与 5120 字节）严格解析与区域防重叠校验**：校验魔数 `0xF2F52010`、`log_sectorsize == 9`、`log_sectors_per_block == 3`（4KB 块）、`log_blocks_per_seg == 9`（512 块 = 2MB 段）、`segment_count`、`segment_count_ckpt`/`sit`/`nat`/`ssa`/`main`、`cp_blkaddr`/`sit_blkaddr`/`nat_blkaddr`/`ssa_blkaddr`/`main_blkaddr`、`root_ino`/`node_ino`/`meta_ino`；校验所有 5 个物理区域按序紧邻、无 32/64 位溢出、互不重叠且总块数不超出镜像实际大小；核对主/备两份 Superblock 关键几何字段一致性。
2. **双 Checkpoint（CP1/CP2）CRC32 校验与版本选主**：在 `cp_blkaddr` 的两个连续段中解析 Checkpoint Header（`checkpoint_ver`、`user_block_count`、`valid_block_count <= user_block_count`、`valid_inode_count`、`ckpt_flags`、`checksum_offset` 必须 `<= 4092` 且按 4 字节对齐），按 F2FS 内核规范对 `[0, checksum_offset)` 计算 `CRC32(init=0xF2F52010)` 并与偏移 `checksum_offset` 处的 32 位校验和比对；选出合法且 `checkpoint_ver` 更大的活跃 Checkpoint（两份均损坏或同版本内容冲突则拒绝），并校验 `alloc_type`/有效位图偏移不越界。
3. **NAT（Node Address Table）映射完整性与节点块 Footer 环路审计**：解析 NAT 块中的 9 字节 `f2fs_nat_entry`（`version`、`ino`、`block_addr`），校验活跃 `root_ino` 与所有被引用的 `nid` 对应的 `block_addr` 均严格落在 Main Area `[main_blkaddr, main_blkaddr + segment_count_main * 512)` 内（禁止回指覆盖 Superblock/CP/NAT/SIT 元数据区），且无两个不同活跃 `nid` 指向同一物理 `block_addr`（交叉块重叠）；对每个被引用的 4KB Node Block 校验其尾部 24 字节 `node_footer`（`nid` 与表项一致、`next_blkaddr` 链无环路不越界）以及 SIT 条目的有效块计数 `vblocks <= 512`。

交付头文件、源码、构建配置与单元测试，覆盖合法最小 F2FS 镜像与双 CP 选主、CP CRC32 篡改、元区域（NAT/SIT/Main）偏移重叠、NAT 条目回指覆盖 CP 区、双 `nid` 指向同物理块以及 `node_footer.next_blkaddr` 环路与 `SIT vblocks > 512` 越界等攻防场景。

---

## 实现：`f2fsscan` 离线静态扫描库

零第三方依赖的 C++17 静态库，在挂载前对不可信 F2FS 镜像做只读、可嵌入的元数据安全审计。

### 交付物

- `include/f2fsscan/f2fsscan.h`：公共接口、F2FS 磁盘布局常量、错误码与结果结构。
- `src/f2fsscan.cpp`：扫描器实现与自实现的 IEEE CRC-32（反射多项式 `0xEDB88320`，对齐 Linux `crc32_le()`；F2FS 以魔数 `0xF2F52010` 作为种子、不做最终异或）。
- `tests/test_image_builder.h`：在内存中合成最小合法/恶意 F2FS 镜像的测试工具。
- `tests/test_f2fsscan.cpp`：24 个测试、35 项断言的单元测试套件。
- `CMakeLists.txt`：静态库 `f2fsscan` 与测试目标，统一施加 `-std=c++17 -Wall -Wextra -Wconversion -Werror`。

### 公共接口

```cpp
#include "f2fsscan/f2fsscan.h"

// 整镜像驻留内存
f2fsscan::ScanResult r1 = f2fsscan::scan(data, size);

// 流式/块设备回调（按需读取，无需整镜像入内存）
f2fsscan::ScanResult r2 = f2fsscan::scan(read_callback, image_size);

if (!r1) {                       // operator bool：error == kOk
    r1.error;                    // 分类错误码
    f2fsscan::scan_error_name(r1.error);
    r1.message;                  // 人类可读诊断
}
r1.geometry;                     // 已校验的 Superblock 几何
r1.checkpoint;                   // 选主后的活跃 Checkpoint
```

### 校验内容

- **双 Superblock（字节偏移 1024 / 5120）**：魔数、`log_sectorsize=9`、`log_sectors_per_block=3`、`log_blocks_per_seg=9`、保留 ino（root=3/node=1/meta=2）；CP/SIT/NAT/SSA/Main 五区域按序紧邻、64 位运算防 32 位回绕、互不重叠且不超出镜像；主备几何字段逐字段一致性。
- **双 Checkpoint**：在 `cp_blkaddr` 两个连续段各解析一个 CP 头；校验 `valid_block_count <= user_block_count`、`checksum_offset ∈ [452,4092]` 且 4 字节对齐、`alloc_type` 范围、当前段号/块偏移不越界、有效位图不越界；按内核规范对 `[0, checksum_offset)` 计算 `CRC32(seed=0xF2F52010)` 比对。选主取 `checkpoint_ver` 更大者；同版本则比较 CP 头（跳过 CP1 块内备 Superblock 窗口 `[1024,5120)`），内容冲突即拒绝；两份均损坏即拒绝。
- **NAT**：按内核公式定位 9 字节 `f2fs_nat_entry`（每段末块为版本位图，跳过）；活跃表项（地址非 `NULL_ADDR`/`NEW_ADDR`）的 `block_addr` 必须严格落在 Main Area，禁止回指元数据区；要求 root nid 存在映射；不同活跃 nid 不得别名同一物理块。
- **Node Footer**：每个被引用的 4KB 节点块尾部 24 字节 `node_footer` 的 `nid` 必须与 NAT 表项一致；沿 `next_blkaddr` 走链，检测环路与越界（含 `NEW_ADDR`）。
- **SIT**：扫描全部 SIT 块的 74 字节条目，`vblocks & 0x3FF` 必须 `<= 512`。

### 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

若环境内 `ar`/`ranlib` 的 Xcode shim 不可用，可显式指向命令行工具：

```sh
cmake -S . -B build \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

测试在 `-fsanitize=address,undefined` 下同样零告警、零失败。
