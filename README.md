# I3C 控制面离线审计与仲裁库

纯 C++17 标准库实现的 MIPI I3C v1.1.1 离线总线审计、CCC 解码与控制面仲裁组件，面向 BMC / 嵌入式 SoC 安全监控宿主。库按帧序接收规范化 I3C 事务，完成地址、奇校验、`Provisional ID`、设备权限掩码、IBI 速率和主控移交校验。

## 能力

- 识别广播头 `0x7E`、特殊 Hot-Join 头 `0x02`，以及广播 CCC `ENEC 0x00`、`DISEC 0x01`、`RSTDAA 0x06`、`ENTDAA 0x07`、`DEFTGTS 0x08`。
- 识别定向 CCC `SETDASA 0x87`、`SETNEWDA 0x88`、`GETACCCR 0x91`，并接受定向事件控制码 `ENEC_DIRECT 0x80`、`DISEC_DIRECT 0x81`。
- 大端解析 48 位 `Provisional ID`：15 位 Manufacturer ID、1 位类型选择、16 位 Part ID、4 位 Instance ID、12 位 Additional/VAD。
- 解析 8 位 `BCR` 与 `DCR`，提供 `BCR[7:6]` 主控角色字段；二级主控判定值为 `0b10`。
- 校验保留 7 位动态地址槽：`0x00..0x07`、`0x3E`、`0x5E`、`0x6E`、`0x76`、`0x7A`、`0x7C`、`0x7E`、`0x7F`。
- 提供数据字节奇校验、第 9 位 T/PAR 联合校验，以及 DAA/GETACCCR 地址校验字 `(address7 << 1) | odd_parity_bit(address7)`。
- 维护动态地址表、PID 绑定、可信 PID 白名单、二级主控 PID/地址 ACL 和每设备 `ENINT`/`ENCR`/`ENHJ` 掩码。
- `RSTDAA` 清空动态绑定、移交令牌和 IBI 窗口；拦截重复 PID、地址占用、Hot-Join 抢占、`SETNEWDA` 覆盖、DISEC 后 IBI 与 IBI 洪泛。
- `GETACCCR` 仲裁检查 BCR 角色、ACL、响应地址一致性、奇校验、令牌绑定和一次性消费，阻断越权提权、跨地址冒领与旧令牌重放。

## 目录

- `include/i3c_audit/i3c_audit.hpp`：公共类型与 `i3c_audit::Auditor` API。
- `src/i3c_audit.cpp`：纯 C++17 标准库实现。
- `tests/test_i3c_audit.cpp`：无第三方框架的单元测试。
- `CMakeLists.txt`：构建静态库 `i3c_audit` 与测试 `i3c_audit_tests`。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以直接运行：

```sh
./build/i3c_audit_tests
```

测试共 156 项检查，覆盖合法枚举与 `SETNEWDA` 改址、`SETDASA`、保留地址、奇校验破坏、PID 白名单与冒充、Hot-Join 冲突、`DISEC` 后 IBI 洪泛、合法 `GETACCCR` 移交及令牌重放、BCR/ACL/跨地址/校验失败、非法事件掩码和 `DEFTGTS` 解码。

CMake 会在当前 C++ 编译器的真实同目录下寻找 `ar` 与 `ranlib`，以适配只有 CommandLineTools 工具链或系统 `ar` 垫片异常的环境。

## 快速示例

```cpp
#include "i3c_audit/i3c_audit.hpp"

int main() {
    using namespace i3c_audit;

    Policy policy;
    policy.enforce_pid_allowlist = true;
    Auditor auditor(policy);

    const std::uint64_t secure_pid = makeProvisionalId(
        0x042, false, 0x1234, 0x1, 0xABC);
    auditor.addTrustedPid(secure_pid, "trusted-secure-chip");
    auditor.addSecondaryAddressAcl(0x40);

    CccTransaction reset{};
    reset.sequence = 1;
    reset.address = kBroadcastAddress;
    reset.ccc = CCC_RSTDAA;
    auditor.observeCcc(reset);

    EntdaaEntry entry{};
    entry.pid_bytes = encodeProvisionalId(0x042, false, 0x1234, 0x1, 0xABC);
    entry.bcr = 0x82;
    entry.dcr = 0x11;
    entry.address = 0x30;
    entry.parity_encoded_address_byte = parityEncodedAddress(0x30);

    EntdaaReport report{};
    report.sequence = 2;
    report.entries.push_back(entry);
    auditor.observeEntdaa(report);

    CccTransaction enable_interrupts{};
    enable_interrupts.sequence = 3;
    enable_interrupts.address = kBroadcastAddress;
    enable_interrupts.ccc = CCC_ENEC;
    enable_interrupts.payload = {kEventInterrupt};
    auditor.observeCcc(enable_interrupts);

    IbiEvent ibi{};
    ibi.sequence = 4;
    ibi.source_address = 0x30;
    auditor.observeIbi(ibi);

    return auditor.issues().empty() ? 0 : 1;
}
```

## 帧模型约定

- `CccTransaction::address` 保存 7 位逻辑地址；广播 CCC 使用 `0x7E`，定向 CCC 使用当前动态地址或静态地址。
- `ENEC` / `DISEC` 载荷为一个事件掩码字节：`ENINT=0x01`、`ENCR=0x02`、`ENHJ=0x04`。
- `SETNEWDA` / `SETDASA` 的地址载荷编码为 `new_address7 << 1`，最低位为 `0`；若抓包包含第 9 位 T/PAR 位，可填入 `write_parity_bits` 做逐字节奇校验。
- DAA 地址分配与 `GETACCCR` 响应使用 `(address7 << 1) | odd_parity_bit(address7)`，使整个 8 位地址/校验字满足奇校验；`GETACCCR` 解码出的地址必须与 CCC 目标地址和令牌绑定地址一致。
- `0x02` 是协议保留的 Hot-Join 特殊头，不是可分配动态地址；库通过 `observeHotJoin()` 单独分类，普通动态地址校验仍将其列入保留槽。
- `requestHandoff()` 生成的 token 是离线审计关联/防重放令牌，用于关联 CRR 与 `GETACCCR` 响应；真实 I3C `GETACCCR` 线响应本身只包含标准地址校验字节。成功消费后的令牌再次提交会返回 `HandoffTokenReplay`。

## 威胁验证映射

- 合法枚举、`ENEC`、IBI 与 `SETNEWDA` 改址：`testLegalEnumerationAndAddressChange()`、`testSetDasaDirectAddressChange()`。
- 保留地址与奇校验破坏：`testReservedAddressAndParityDestruction()`。
- 可信 PID 白名单、PID 复用冒充与 Hot-Join 地址抢占：`testProvisionalIdImpersonationAndHotJoinConflict()`。
- `DISEC ENINT` 后 20 次 IBI 及洪泛阈值：`testDisecThenIbiFlood()`。
- 合法 `GETACCCR`、旧令牌重放、未知令牌、错误 BCR、ACL 拒绝、跨地址和坏校验：`testValidGetAcccrAndTokenReplay()`、`testIllegalGetAcccrEscalation()`。
- `DEFTGTS` 正常结构和保留地址扫描：`testDeftgtsStreamDecoding()`。

## 额外验证

除 CMake/CTest 外，库与测试已使用 Apple Clang 21 的 `-Wall -Wextra -Wpedantic` 以及 `-fsanitize=address,undefined` 编译运行，结果均为 0 失败。工程不依赖第三方库或网络，可集成到嵌入式宿主的离线审计工具、CI 测试或总线抓包后处理流水线。
