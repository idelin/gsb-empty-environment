# Mali MMU 多租户隔离校验库

面向 ARM Mali Bifrost/Valhall GPU MMU 验证宿主的零第三方依赖 C++17
静态库。库不直接访问 GPU 硬件，而是在宿主提供的稀疏物理内存模型中保存
页表，完成 AArch64 4 KiB 粒度的 L0-L3 页表遍历、权限检查和跨租户隔离
审计。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

主目标为 `mali_mmu_isolation`，CMake 别名是
`MaliMmu::isolation`。库只依赖 C++17 标准库和系统线程库。

## 描述符模型

每个页表项是 64 位值，使用以下验证模型：

| 位域 | 含义 |
| --- | --- |
| `[0]` | 有效位；为 0 表示无效项 |
| `[1:0]` | `01` 为块描述符，`11` 为页表指针或 L3 叶子页 |
| `[2]` | `READ_ENABLE` |
| `[3]` | `WRITE_ENABLE` |
| `[4]` | `EXECUTE_NEVER` |
| `[11:5]` | 保留位，必须为 0 |
| `[47:12]` | 48 位物理输出地址，4 KiB 对齐 |
| `[63:48]` | 保留位，必须为 0 |

各级允许的描述符类型如下：

- L0：仅页表指针。
- L1：页表指针或 1 GiB 大块。
- L2：页表指针或 2 MiB 大块。
- L3：仅 4 KiB 叶子页。

L1/L2 块描述符的输出基地址必须分别按 1 GiB/2 MiB 对齐。页表指针
按 4 KiB 对齐，并检测最长四级路径中的页表环。

`pte::make_table()`、`pte::make_block()` 和 `pte::make_page()` 提供
对应的编码辅助函数。`decode_descriptor(raw, level)` 可独立检查描述符，
其中 `level` 取 `0` 到 `3`。

## 权限继承

遍历从根页表的全权限上限开始。每一级页表描述符也携带权限位，子级只能
清除权限，不能重新启用父级已关闭的读、写或执行权限。违反该规则返回
`PermissionMonotonicityViolation`。

叶子访问规则：

- 读访问要求 `READ_ENABLE=1`。
- 写访问要求 `WRITE_ENABLE=1`。
- 执行访问要求 `EXECUTE_NEVER=0`。

`check_access()` 和 `check_shader_access()` 校验从虚拟地址开始的完整
字节区间。非对齐访存按 4 KiB 页和 1 GiB/2 MiB 大块边界逐段检查；一旦
某段落入只读、未映射、保留位异常或被锁定的区间，就立即返回首个故障
地址。

## 地址空间与锁

引擎维护 AS0 至 AS7 共 8 个槽位，每个槽位保存 `AS_TRANSTAB`、
`AS_TRANSCFG`、`AS_MEMATTR` 和单段 `AS_LOCKADDR` 状态。根页表地址
必须为 48 位物理地址且按 4 KiB 对齐。

`AS_LOCKADDR` 语义：

- `set_lockaddr(as, va, length)` 锁定区间，重叠访存返回
  `AddressSpaceLocked`。
- `begin_invalidation(as, va, length)` 同时设置锁和失效屏障，重叠访存
  返回 `InvalidationBarrierPending`，并清除该区间的观测映射。
- `complete_invalidation()` 只有屏障未完成且区间完全匹配时才清除锁。
  `clear_lockaddr()` 在屏障未完成时也会拒绝清除，避免绕过失效屏障。

所有地址空间状态、页表读写、观测映射和锁状态由同一互斥量保护；因此
失效屏障开始后，正在进行或后续到达的重叠访存都不会绕过锁区。

## 跨租户隔离

成功翻译的块/页会记录到观测映射表。不同 AS 映射到重叠物理页时执行
以下默认策略：

- 一侧可写、另一侧可执行时返回 `CrossTenantWriteExecute`。
- 一侧可写而另一侧为只读时返回 `CrossTenantPhysicalAlias`。
- 双方都只读时默认允许共享。
- 通过 `protect_physical_range()` 标记的保护物理页默认禁止跨 AS
  别名，返回 `ProtectedPhysicalAlias`。
- `allow_physical_sharing()` 可对指定物理区间显式放行读写别名，但
  写/执行组合仍会被拦截。
- `deny_all_cross_tenant_aliases` 可将策略收紧为禁止任何跨 AS 物理
  别名。

`observe_range()` 可主动扫描一段虚拟地址并注册映射，用于在不触发实际
访存的情况下审计大块映射。`audit_cross_tenant_aliases()` 会重新审计
已观测映射。

## 使用示例

```cpp
#include "mali_mmu/isolation.hpp"

mali_mmu::MmuEngine engine;

// 在稀疏物理内存中写入根页表项和下级页表。
std::uint64_t root = 0x1000;
std::uint64_t l1 = 0x2000;
std::uint64_t descriptor = mali_mmu::pte::make_table(l1);
engine.write_physical(root, &descriptor, sizeof(descriptor));

auto configured = engine.configure_address_space(0, root);
if (!configured) {
  // configured.code 给出错误码。
}

// 安装剩余的 L1/L2/L3 页表项和叶子页后：
auto result = engine.check_access(0, 0x1000, 8,
                                  mali_mmu::AccessType::Write);
if (!result) {
  // result.status.code、result.fault_address。
}
```

物理内存模型是稀疏的，默认可寻址范围为 48 位。构造 `MmuEngine` 时可用
第一个参数收紧物理地址上限，通过 `CrossTenantPolicy` 调整别名策略。

## 测试覆盖

`tests/test_isolation.cpp` 使用内置断言，不引入测试框架。现已覆盖：

- L1 1 GiB 大块、L2 2 MiB 大块和 L3 4 KiB 叶子页的四级遍历。
- 保留位、48 位输出地址宽度、无效项、错误层级类型、块基址未对齐。
- 非规范 48 位虚拟地址和 64 位虚拟偏移加长度回绕。
- 下级页表权限不能重新放宽。
- 非对齐写访问跨 4 KiB 页进入只读页。
- 非对齐写访问跨 1 GiB 大块进入只读块。
- 跨租户写/执行冲突、非法可写别名、保护页别名和显式共享放行。
- AS_LOCKADDR 锁区拦截、失效屏障及其并发访问。
- 大块映射的主动观测与跨租户别名审计。
