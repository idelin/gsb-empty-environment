面向微内核对象安全管理器与进程隔离宿主，实现可嵌入的纯 C++17 标准库组件（无第三方依赖），建模 Fuchsia Zircon 的句柄权限衰减与分层 Job 强制策略。内核对象句柄携带 32 位 zx_rights_t 掩码（含 ZX_RIGHT_DUPLICATE、ZX_RIGHT_TRANSFER、ZX_RIGHT_READ、ZX_RIGHT_WRITE、ZX_RIGHT_EXECUTE、ZX_RIGHT_MAP 等），复制或经通道移交句柄时须核验对应前提权限并保证目标权限集为源句柄的子集，拦截无权复制与提权转移。Job 树按父子层级维护 ZX_POL_BASIC 规则表（涵盖 ZX_POL_BAD_HANDLE、ZX_POL_VMAR_WX、ZX_POL_NEW_VMO、ZX_POL_AMBIENT_MARK_VMO_EXEC 等），每项绑定动作（ALLOW/DENY/KILL）与覆盖标志（OVERRIDE_ALLOW/OVERRIDE_DENY）；一旦祖先设定 OVERRIDE_DENY，子孙 Job 无论采用 ZX_POL_ABSOLUTE 还是 ZX_POL_RELATIVE 模式均不得放宽该项，绝对模式遇冲突整批失败回滚。同步在 VMAR 映射 VMO 时强制 W^X 隔离，拒绝未获环境可执行许可时的读写并存映射或非法可执行转换。提供可链接库接口与单元测试验证策略锁定、绝对模式回滚与 W^X 违例。

## 结构

- `include/zx/rights.hpp` — `zx_rights_t` 32 位权限掩码常量与子集判定。
- `include/zx/handle.hpp` / `src/handle.cpp` — `HandleTable`：`duplicate`/`transfer` 的前提权限核验与权限衰减（目标权限必须为源句面子集），移交成功后源句柄被消费。
- `include/zx/policy.hpp` / `src/policy.cpp` — `Job` 树与 ZX_POL_BASIC 规则表；`OVERRIDE_DENY` 锁定子树，`ZX_POL_ABSOLUTE` 冲突整批回滚，`ZX_POL_RELATIVE` 跳过冲突项。
- `include/zx/vmar.hpp` / `src/vmar.cpp` — `Vmo`/`Vmar`：W^X 强制（`ZX_POL_VMAR_WX`）、可执行 VMO 创建（`ZX_POL_NEW_VMO`）与可执行转换（`ZX_POL_AMBIENT_MARK_VMO_EXEC`）门控。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

链接方式：`target_link_libraries(your_target PRIVATE zxmodel)`，头文件命名空间为 `zx`。
