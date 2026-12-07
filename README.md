机密计算与内核完整性仿真平台需要接入一个纯 C++17 标准库编写的虚拟信任级别（VTL）内存隔离库，用来校验基于虚拟化的安全机制（VBS）下 VTL0 普通内核与 VTL1 安全内核之间的权限边界及 HVCI（Hypervisor-Protected Code Integrity）不变量。库为每个客户机物理页（GPA，支持 4 KiB 与 2 MiB 大页拆分）维护独立的 VTL0 与 VTL1 二级地址转换权限（读、写、用户态执行、内核态执行）以及 VTL1 施加的保护掩码（NoAccess、ReadOnly、ReadWrite、NoExecute）。当执行内存保护修改操作（类似 HvModifyVtlProtectionMask）时，只允许高信任级 VTL1 收紧或保护目标页对 VTL0 的可见性，严禁 VTL0 修改任何已被 VTL1 保护的页属性或请求向 VTL1 注入可执行映射；在 HVCI 模式下，强制任何 GPA 不得同时具备 VTL0 可写与 VTL0 内核可执行权限，且一旦页面经签名校验放行进入 VTL0 内核可执行态，禁止未经撤销与 TLB 刷新直接回退为可写态。跨域切换（VTL_CALL / VTL_RETURN）须核对 VTL1 入口点白名单并确保受保护寄存器上下文隔离，防恶意 VTL0 借大页拆分别名或未对齐入口绕过 VTL1 屏障。提供单元测试验证 VTL 权限压制、HVCI 严格 W^X 生命周期、大页拆分一致性与非法 VTL_CALL 拦截。

---

## 实现与验证（vtl_isolation）

本目录交付纯 C++17 标准库 `vtl_isolation`（仅依赖标准库，无第三方组件）与 19 个单元测试及 1 个端到端演示，完整覆盖任务要求：VTL 权限压制（四种保护掩码与 VTL0/VTL1 独立权限按位 AND）、HVCI 严格 W^X 生命周期（SHA-256 签名可信校验、授权后禁止直接回退、撤销加 TLB 刷新协议）、4 KiB 与 2 MiB 大页拆分一致性及拆分别名攻击防护、VTL_CALL/VTL_RETURN 入口白名单、对齐校验与受保护寄存器上下文隔离。

构建与测试：

```sh
cmake -S . -B build -G "Unix Makefiles"
cmake --build build -j
ctest --test-dir build --output-on-failure
```

设计细节、错误码与测试-需求映射见 `docs/guide.md`；单元测试位于 `tests/`，端到端演示位于 `examples/demo.cpp`（已注册为 ctest 冒烟用例）。
