面向经典高可靠 UNIX 内核隔离验证宿主，用纯 C++17 标准库编写 HP PA-RISC 2.0 空间分段与保护标识裁决库。PA-RISC 2.0 通过 8 个空间寄存器（SR0–SR7）与 64 位偏移合成全局虚拟地址（按指令显式空间字段或偏移高位选择对应 SR），并在 TLB 条目中携带 31 位访问标识 AID 与 7 位访问权 AR（包含类型 0 至 7 及双特权阈值 PL1、PL2）。当 PSW.P 保护标识校验启用时，每次访存须在四组保护标识寄存器（PID1–PID4）中寻找与条目 AID 匹配的槽位（AID=0 为公共页无需匹配）；若命中的 PID 槽位设有写禁止位（Write-Disable），即使 AR 允许写入也必须驳回写操作。特权级提升严格受控于网关页（AR 类型 4 至 7）：只有执行 GATEWAY 指令且当前特权级满足 PL2 >= current_PL >= PL1 时才可将新特权级提升至 PL1，普通跳转或取指不得借网关页降级为低数值高特权；同时，对 SR5–SR7 的空间寄存器写操作（MTSP）在非零特权级下必须拦截。请交付库代码与覆盖空间合成、PID 写禁止覆盖、网关提权边界与越权写 SR5–SR7 的单元测试。

## 交付内容

- `include/parisc20/protection.hpp`：公共 API 与架构模型（SR/PID/TLB/AR/网关）。
- `src/protection.cpp`：空间合成、PID 写禁止裁决、网关提权与 MTSP 拦截实现。
- `tests/`：零第三方依赖的 C++17 单元测试与最小测试框架。
  - `test_space_synthesis.cpp`：显式/隐式 SR 选择与 GVA 合成。
  - `test_pid_write_disable.cpp`：PID 匹配、AID=0 公共页与 Write-Disable 覆盖。
  - `test_gateway.cpp`：GATEWAY 提权窗口边界与普通跳转不可提权。
  - `test_mtsp.cpp`：越权写 SR5–SR7 拦截，及 AR 编解码与端到端裁决。
- `docs/DESIGN.md`：裁决规则与需求-实现-测试对照说明。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

当前共 30 个测试用例，Debug/Release 均以 `-Wall -Wextra -Wpedantic -Werror`
编译通过，且仅使用 C++17 标准库。
