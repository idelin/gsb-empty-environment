# OS 2200 段基址与门控隔离引擎

一个只依赖 C++17 标准库、可直接嵌入 Unisys 2200 仿真内核的段保护和门控切换引擎。取指、访存、`CALL`、`GOTO` 与返回译码模块通过本引擎完成地址翻译、权限检查和原子状态切换，不自行修改基址寄存器或返回控制栈。

## 已实现的安全规则

- 维护 32 个活动基址寄存器 `B0`–`B31`。
- 维护 8 级库描述符表 `BDT L0`–`L7`，每级以 `DescriptorId` 索引。
- 当前 `AccessKey` 的 `ring` 与 `domain` 必须同时匹配描述符 `AccessLock` 才选用 `SAP`；否则选用 `GAP`。
- `ring 0` 为最高特权环。跨域访问以及直接提升特权均被拒绝。
- 描述符包含基址、包含式 `L..U` 字节界限和以 2 为底的粒度位移。基址与 `L` 必须按粒度对齐，每次访问的起始偏移也必须按粒度对齐。
- `B0` 只用于取指。通过 `B0` 的读写和通过 `B1`–`B31` 的取指都会失败；`activateBaseRegister(0, ...)` 还要求目标描述符具备执行权限。
- 普通描述符只能接受同域、非提权的直接 `CALL`/`GOTO`。目标环编号小于当前环编号时返回 `PrivilegeEscalation`。
- Gate Bank 是独立描述符。门入口偏移必须落在 `L..U` 内、是 `gateSize` 的整数倍并且精确命中已配置入口。
- Gate 的替换密钥必须同时匹配目标描述符的 `ring` 与 `domain`，目标还必须以该替换密钥获得 `SAP.execute`。
- Gate 的替换密钥由 Gate Bank 配置，调用方无法在 `CALL`/`GOTO` 请求中注入。
- `CALL` 在成功提交时压入内部 RCS 帧并返回不可预测的一次性令牌；`GOTO` 不压栈。
- RCS 帧不对外暴露。`returnFromRcs(token)` 只接受引擎签发的栈顶令牌，并核对当前执行基址与密钥；伪造、过期、重放和篡改均返回 `ForgedReturnFrame`。
- 运行期操作先完成全部校验，再一次性提交基址、密钥和 RCS。任何失败都保持原 `B0`–`B31`、`AccessKey` 与 RCS 不变。

## 文件

- `include/unisys2200/segment_engine.hpp`：规范公开接口。
- `src/segment_engine.cpp`：引擎实现。
- `tests/segment_engine_tests.cpp`：无外部测试框架的行为测试。
- `segment_engine.hpp`、`include/segbase/segment_engine.hpp`、`include/os2200/segment_engine.hpp`：兼容包含入口。

## 最小示例

```cpp
#include "segment_engine.hpp"

using os2200::AccessKey;
using os2200::AccessLock;
using os2200::DescriptorRef;
using os2200::LibraryDescriptor;
using os2200::Permissions;
using os2200::SegmentIsolationEngine;

SegmentIsolationEngine engine(AccessKey{2, 1});

LibraryDescriptor code;
code.accessLock = AccessLock{2, 1};
code.sap = Permissions::executeOnly();
code.base = 0x10000;
code.bounds = {0, 0x0fff, 0};
engine.installDescriptor(0, 1, code);

if (!engine.activateBaseRegister(0, DescriptorRef{0, 1}).ok()) {
    // 基址切换失败，所有 B0-B31 保持不变。
}

auto fetched = engine.fetch(0x100);
if (!fetched.ok()) {
    // 查询 fetched.status.code。
}

auto call = engine.call(DescriptorRef{0, 1}, 0x100, 0x108);
if (call.ok()) {
    // 执行目标处代码；返回时：
    auto ret = engine.returnFromRcs(call.rcsToken);
}
```

## API 约定

### 描述符

`LibraryDescriptor` 的普通字段：

| 字段 | 含义 |
|---|---|
| `accessLock` | 目标的 `ring`/`domain` 访问锁 |
| `gap` | 密钥不匹配锁时采用的通用权限 |
| `sap` | 密钥双维匹配锁时采用的专用权限 |
| `base` | 物理基址 |
| `bounds.lower` / `bounds.upper` | 包含式偏移界限 `L`/`U` |
| `bounds.granularityShift` | 粒度 `2^shift`，0 表示字节粒度 |

提供 `gateBank` 时该描述符是 Gate Bank，不能作为数据或指令段绑定到活动基址寄存器。`GateBank::gateSize` 必须是大于零的 2 的幂，安装时即检查入口越界、重复和对齐。

### 基址寄存器

`activateBaseRegister(index, descriptorRef)` 验证：

1. `index < 32` 且描述符存在；
2. 目标不是 Gate Bank；
3. 目标域等于当前密钥域；
4. 目标环编号不小于当前环编号；
5. 当前密钥按 GAP/SAP 选择后至少获得一项权限；
6. 若 `index == 0`，还必须获得执行权限。

### 地址翻译

`read`、`write`、`fetch` 返回 `AccessResult`。成功时 `physicalAddress = descriptor.base + offset`；失败时不产生部分翻译结果。

访问检查顺序为：寄存器有效性、B0 专属规则、描述符存在性、L/U 与溢出、粒度、GAP/SAP 权限。`size` 必须大于零。

### 控制转移

`call`/`goTo` 的 `destination` 若指向普通描述符，则按直接转移规则检查；若指向 Gate Bank，则 `offset` 解释为门入口偏移。成功结果中的 `nextOffset` 是新执行位置的段内偏移。

`returnFromRcs` 成功时恢复调用前的 `AccessKey` 与完整 `B0`–`B31` 快照，并返回调用前保存的返回偏移。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以关闭测试目标：

```sh
cmake -S . -B build -DSEGMENT_ENGINE_BUILD_TESTS=OFF
```

库目标是 `segment_engine`，CMake 别名是 `unisys2200::segment_engine`。

## 嵌入约束

- 本引擎不持有内存内容，只负责保护检查和物理基址翻译；仿真核在成功结果后执行实际内存访问。
- 描述符安装/删除属于加载器或内核配置接口，不是普通用户态指令。
- 一个 `SegmentIsolationEngine` 对应一个模拟处理器；实例内部不加锁。
- 分配失败可抛出标准库异常；在抛出前，架构寄存器与 RCS 不会被部分修改。
