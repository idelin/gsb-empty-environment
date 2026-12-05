物联网固件仿真宿主在模拟 Nordic nRF91/nRF54 系列 MCU 的 Armv8-M TrustZone 运行态时，需要准确裁决非安全固件试图越界访问安全外设寄存器或借由 EasyDMA 通道读写受保护存储区的行为。请为该 C++17 仿真宿主实现可嵌入的 SPU（System Protection Unit）硬件隔离仲裁库。

核心模型覆盖四类寄存器组与权限域：1）Flash 区域表（`FLASHREGION[n].PERM`），每槽管理固定 32KB 对齐块，含 `READ`、`WRITE`、`EXECUTE`、`SECATTR`（安全属性位）及一次性锁定 `LOCK` 位；2）RAM 区域表（`RAMREGION[n].PERM`），每槽管理固定 8KB 对齐块，具备同等读写执行、安全属性与锁定位；3）外设归属表（`PERIPHID[id].PERM`），以 8 位外设槽位标识，含 `SECATTR`、`DMASEC`（安全 DMA 使能）、`PRESENT`（硬件存在位）、`SECUREMAPPING`（固定安全/固定非安全/可编程/分域模式）与 `LOCK`；4）外部域配置（`EXTDOMAIN[k].PERM`）及端口引脚映射（`GPIOPORT[p].PERM`）。

安全不变量与防护约束：任何标记 `LOCK=1` 的区域或外设条目在硬复位前拒绝后续写改写，且对 `SECUREMAPPING` 为固定安全或固定非安全的外设不得修改 `SECATTR`；非安全 CPU 事务访问 `SECATTR=1` 的 Flash、RAM 或外设必须触发安全故障（`SecFault`）并记录违规源地址、事务类型与域号；开启 EasyDMA 的外设在执行总线搬运时，若外设自身处于非安全态或 `DMASEC=0`，其源地址与目的地址跨越的任何 8KB/32KB 块中只要存在 `SECATTR=1` 或缺少对应 `READ`/`WRITE` 权限即须整笔阻断，防止跨块边界的 DMA 越权读写；处于可编程外设分域模式时，仅允许外设按其当前归属域访问对应引脚集合。跨槽位非对齐访问（如横跨相邻两个 8KB RAM 块的 4 字节读写）必须拆分为各块独立校验且全部放行方可成功。

请以 C++17 标准库独立构建，不引入第三方库，在 macOS 下以 `-Wall -Wextra` 干净编译，并附带自包含单元测试，覆盖锁定位防改写、跨块非对齐访问拆分、EasyDMA 安全属性越界拦截、固定映射外设不可降级以及硬复位状态恢复。

## 实现说明

本目录提供可嵌入的 C++17 SPU 仲裁库：

- `include/gsb/spu/spu.hpp`：公共类型与 `gsb::spu::Spu` 仲裁接口。
- `src/spu.cpp`：寄存器权限、锁定/固定映射规则、地址分块、CPU/EasyDMA/GPIO 裁决和违规记录。
- `tests/test_spu.cpp`：仅依赖标准库和自带断言框架的单元测试。

默认内存映射为 Flash 基址 `0x00000000`、32 个 `32 KiB` 区域，RAM 基址 `0x20000000`、32 个 `8 KiB` 区域；表数量和基址可通过 `gsb::spu::SpuConfig` 调整。跨区域或跨块访问会被拆成 `BlockCheck`，每个块独立检查安全属性和 `READ/WRITE/EXECUTE` 权限，只有全部块通过才允许整笔事务。

EasyDMA 的有效总线安全态为外设 `SECATTR=1` 且 `DMASEC=1`；否则按非安全 DMA 裁决。DMA 的源端点按 `READ`、目的端点按 `WRITE` 检查其覆盖的全部 Flash/RAM 块，任一块命中安全属性或权限不足都会整笔阻断。

## 构建与测试

使用 CMake：

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

也可以直接用 macOS Clang 编译自包含测试：

```sh
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Iinclude \
  tests/test_spu.cpp src/spu.cpp -o "$TMPDIR/spu_unit_tests"
"$TMPDIR/spu_unit_tests"
```

快速集成时，将 `include/` 加入头文件搜索路径并编译 `src/spu.cpp` 即可；库不依赖第三方库，也不使用全局可变状态。
