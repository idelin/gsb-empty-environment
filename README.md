# rdma_guard — 虚拟化 RDMA 内存键与访问控制校验库

面向高性能集群中 Soft-RoCE / 虚拟化 HCA 数据面的 **C++17** 内存键（`L_Key` /
`R_Key`）与访问控制校验库。库本身只使用 C++17 标准库，无任何外部依赖，可作为
静态库链接，也可直接把 `src/rdma_guard.cpp` 加入宿主工程编译。

它在设备模拟层 / 网卡驱动放行 WQE 或处理入站 RDMA 请求之前，统一强制四类隔离
不变量：PD 归属严格一致、权限位满足操作、Key Tag 随失效/重用立即作废旧键、
地址范围无回绕且完全落在注册区间内。

## 目录结构

```
include/rdma_guard/rdma_guard.hpp   # 唯一公共头：键编解码、枚举、AccessController
src/rdma_guard.cpp                  # 状态表与全部校验实现（C++17）
tests/test_rdma_guard.cpp           # 自包含测试集（13 个用例 / 192 项断言）
examples/basic_usage.cpp            # 注册 -> 放行 -> 跨 PD 盗用拦截的最小示例
CMakeLists.txt                      # 静态库 + 测试(ctest) + 示例 + 安装规则
```

## 32 位内存键布局

```
 31                      8 7       0
+------------------------+---------+
|  24-bit slot index     | 8-bit   |
|  (状态表槽位下标)       | Key Tag |
+------------------------+---------+
```

- `key = (slot_index << 8) | key_tag`，由 `encode_memory_key` /
  `key_slot_index` / `key_tag_value` 操作。
- 每个键槽维护一个 8 位递增 Tag：**每次签发（含注销/失效后槽位被重用）Tag 都
  前进**。旧键即使索引相同，也会因 Tag 不匹配返回 `Status::KeyTagMismatch`；
  槽位已释放时返回 `Status::KeyRevoked`。
- 键值 `0` 与越界索引视为 `Status::KeyInvalid`。

## 状态表与校验流水线

`rdma_guard::AccessController` 内部维护四张表（均带互斥锁，公共方法线程安全）：

| 表 | 关键状态 | 生命周期 |
| --- | --- | --- |
| PD（保护域） | `number` | `create_protection_domain()` |
| QP（队列对） | `number`, `pd_number`, `Active/Destroyed` | `create_queue_pair(pd)` / `destroy_queue_pair` |
| MR（内存区域） | `pd`, `va`, `len`, `access`, `Registered/Deregistered`, key+slot | `register_memory_region` / `deregister_memory_region` |
| MW（内存窗口） | Type1/Type2, `Unbound/Bound/Invalidated`, 父 MR、窗口范围、绑定 QP、权限、key | `create_memory_window` / `bind_memory_window` / `invalidate_memory_window` |

每笔操作的校验顺序（任一失败即返回对应 `Status`）：

1. QP 存在且 `Active`（`QpNotFound` / `QpNotActive`）。
2. 解析 32 位键：索引合法 → 槽位未释放 → Tag 当前值匹配
   （`KeyInvalid` / `KeyRevoked` / `KeyTagMismatch`）。
3. 键对象状态必须可用：MR `Registered`；MW `Bound`（`MrNotRegistered` /
   `MwNotBound` / `MwInvalidated`）。
4. **PD 严格相等**：键对象的 PD 必须等于发起 QP 的 PD（`PdMismatch`）——
   这是跨租户隔离的核心，仅凭键有效不放行。
5. 权限位满足操作要求（`PermissionDenied`）：
   - 本地 SGE 读（Send 源）：有效同 PD 即可（本地读默认可用）；
   - 本地 SGE 写（Recv/DMA 写缓冲）：需 `LOCAL_WRITE`；
   - RDMA Read：需 `REMOTE_READ`；
   - RDMA Write：需 `REMOTE_WRITE`；
   - Compare-and-Swap / Fetch-and-Add：需 `REMOTE_ATOMIC`；
   - 向 MR 绑定 MW：父 MR 需 `MW_BIND`，且 MW 绑定权限必须是父 MR 权限的子集。
6. Type-2 MW 额外要求 `bound_qp_number == 请求 QP`（`QpMismatch`）；
   Type-1 为 PD 级窗口，不钉 QP。
7. 地址/长度：
   - 非零访问先做溢出安全的 `[va, va+len)` 构造，`va + len` 越过 `2^64`
     返回 `AddressOverflow`；
   - 区间必须完全包含于 MR 注册区间或 MW 绑定窗口（`OutOfBounds`）；
   - `len == 0` 的 Read/Write 按 RDMA 惯例跳过地址范围检查（不触碰字节），
     但键/PD/权限鉴权仍然执行；
   - 原子操作固定 8 字节，地址必须 8 字节自然对齐（`AlignmentError`），
     随后同样做 8 字节区间包含检查。

注册期非法权限组合：MR 一旦开启 `REMOTE_WRITE` 或 `REMOTE_ATOMIC`（任一）而
未同时授予 `LOCAL_WRITE`，`register_memory_region` 直接返回
`Status::PermissionCombination`，不签发键。未知/保留权限位返回
`Status::InvalidArgument`。

生命周期完整性：仍有 `Bound` MW 引用的 MR 不允许注销（`ResourceInUse`）；
绑定窗口范围必须落在父 MR 内且自身不回绕；Type-2 绑定的 QP 必须存在、活跃且
与 MW 同 PD。

## 快速使用

```cpp
#include "rdma_guard/rdma_guard.hpp"
using namespace rdma_guard;

AccessController guard;
uint32_t pd = guard.create_protection_domain().value();
uint32_t qp = guard.create_queue_pair(pd).value();

MrInfo mr = guard.register_memory_region(MrRegistration{
    pd, 0x100000, 1 << 20,
    Access::LocalWrite | Access::RemoteRead |
    Access::RemoteWrite | Access::RemoteAtomic}).value();

// 入站 RDMA Write（远端携带 R_Key）
Status s = guard.validate_remote_operation(
    RemoteRequest{qp, mr.key, /*addr=*/0x100100, /*len=*/64},
    RemoteOperation::Write);

// 本地 SGE
guard.validate_local_sge(qp, Sge{mr.key, 0x100100, 64}, SgeUsage::LocalWrite);
```

完整可运行示例见 `examples/basic_usage.cpp`（合法写放行；跨 PD 盗用 R_Key
得到 `PdMismatch`）。

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++17 的编译器（Apple Clang / GCC / Clang 均可）。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

或直接运行测试二进制：`./build/rdma_guard_tests`。

可选开关：`-DRDMA_GUARD_BUILD_TESTS=OFF`、`-DRDMA_GUARD_BUILD_EXAMPLES=OFF`。
安装：`cmake --install build --prefix <prefix>` 会安装静态库与公共头。

> macOS 最小 Command Line Tools 环境中 `/usr/bin/ar` 可能是依赖
> `xcode-select`/`xcrun` 的失效 shim；CMake 脚本会在检测到该 shim 且
> `/Library/Developer/CommandLineTools/usr/bin/ar` 存在时自动改用真实工具，
> 无需额外配置。Linux 不受影响。

测试集覆盖（`tests/test_rdma_guard.cpp`）：

- 键 24+8 编解码与位分离；
- 正常 MR 注册与远程 Read/Write/CAS/FAA、本地 SGE 放行；
- 跨 PD 盗用 `R_Key`/`L_Key` 阻断（含猜解键、越界索引、错误 Tag）；
- 注销后旧键立即 `KeyRevoked`，槽位重用后旧 Key Tag 重放 `KeyTagMismatch`；
- Type-2 MW 跨 QP 访问 `QpMismatch`、窗口超出父 MR 绑定拒绝、Type-1 同 PD
  可用与权限收窄；
- 64 位地址加法回绕、注册/绑定回绕、越界与精确边界、零长度特例；
- 原子非 8 字节对齐 `AlignmentError`、对齐但越界 `OutOfBounds`；
- `REMOTE_WRITE/REMOTE_ATOMIC` 缺 `LOCAL_WRITE` 的注册拦截；
- 权限位矩阵、MW 绑定策略/失效/重复绑定、QP 销毁、未知句柄、容量上限。

## 嵌入说明与边界

- 库不接触真实内存，只做策略判定；宿主在每个 WQE / 入站请求路径调用
  `validate_*`，依据返回 `Status` 放行或丢弃（建议同时计数与告警）。
- 键的 8 位 Tag 按规范为回绕计数；单次“注销→重用”周期内旧键必然失配。
  若宿主在极端高频重用（同槽位 256 次以上）下需要抗 Tag 回绕重放，可在宿主
  侧为键增加随机/宽 Tag 或在每次失效后更换槽位分配策略；本库严格实现题述
  24+8 位格式并在状态层叠加对象生命周期校验。
- 所有校验为纯逻辑、无系统调用、无动态内存之外的副作用；`AccessController`
  内部加锁，可在多线程数据面共享单个实例。
