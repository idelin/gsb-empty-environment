# tpm2nv — 嵌入式 TPM 2.0 NV 策略会话与单调防回滚库

零外部依赖的 C++17 静态库，为可信根固件安全宿主建模 TPM 2.0 的 NV 单调
计数器、PCR 库、策略会话（PolicySession）状态机、HMAC 授权与字典攻击
（DA）锁定。SHA-256/HMAC-SHA256 全部为内置确定性实现，无堆分配、无系统
调用、无异常/RTTI，可直接嵌入固件。

## 安全模型

- **滚动 `policyDigest`**：每次 `PolicyPCR`/`PolicyNV` 按
  `H(policyDigest_old || commandCode || cpHash)` 延展（TPM 2.0 Part 1
  §23.2.4）。命令顺序错误或遗漏任一断言都会得到不同摘要。
- **复合条件解锁**：仅当 `policyDigest == nvIndex.authPolicy`、PCR 快照
  与当前 PCR 库一致、且 HMAC 同时绑定 `nonceCaller` 与滚动 `nonceTPM` 时，
  `NV_Increment`/`NV_Write`/`NV_Read` 才放行；条件未满足前写入保持锁定。
- **单调计数器**：`TPMA_NV_COUNTER` 索引只能经 `NV_Increment` 加一，
  禁止 `NV_Write`；`snapshot/restore` 额外拒绝任何使已提交计数器倒退的镜像。
- **会话单次消费与防重放**：默认会话授权一次即退役；`continueSession`
  保留会话会记录全部已用 `nonceCaller`（重放返回 `kReplay`）、轮换
  `nonceTPM`，并在授权后重置策略摘要，必须重新断言完整策略。
- **字典攻击防护**：错误 HMAC 计数，达到阈值进入锁定冷却，冷却结束自动
  清零；`TPMA_NV_NO_DA` 索引不参与 DA 计数。
- **ORDERLY 语义**：`TPMA_NV_ORDERLY` 计数器未调用 `commitOrderlyState()`
  时，`powerCycle()` 回滚到上次已提交值；普通计数器立即持久。

## 目录

- `include/tpm2nv/tpm2nv_types.hpp` — TPMA_NV/TPM_CC/TPM_EO/TPM_RC 常量
- `include/tpm2nv/sha256.hpp` — 内置 SHA-256 与 HMAC-SHA256 原语
- `include/tpm2nv/tpm2nv.hpp` — NV 表、PCR、策略会话与授权公共 API
- `src/sha256.cpp`、`src/tpm2nv.cpp` — 实现
- `tests/test_tpm2nv.cpp` — 8 组共 180 项断言（含 KAT 与攻击拦截）

## 构建与测试

要求编译器支持 C++17。严格编译选项（含题目要求的四个开关）：

```sh
make test            # clang++ -std=c++17 -Wall -Wextra -Wconversion \
                     #   -Wpedantic -Werror -O2
```

CMake 等价方式：

```sh
cxx=/Library/Developer/CommandLineTools/usr/bin/clang++
CXX=$cxx cmake -S . -B build-cmake
cmake --build build-cmake
ctest --test-dir build-cmake --output-on-failure
```

库本体同时通过 `-fno-exceptions -fno-rtti` 以及 `-O0/-O2/-O3` 编译回归。
容量（NV 索引数、数据长度、PCR/会话数）可用 `TPM2NV_*` 宏在编译期覆盖。

## 典型集成流程

1. `nvDefine()` 创建带 `TPMA_NV_COUNTER | TPMA_NV_POLICYWRITE` 的索引，
   `authPolicy` 由 **trial 会话**依次执行 `PolicyPCR` + `PolicyNV` 后导出。
2. 运行期 `startAuthSession()` 建立真实策略会话，按相同顺序重新断言策略；
   PCR 被重新延展或 `PolicyNV` 比较失败都会使最终摘要偏离 `authPolicy`。
3. 宿主用 `cpHashNvIncrement()` 与 `computeCommandHmac()` 构造授权块，
   调用 `nvIncrementAuthorized()`；HMAC 输入为
   `sessionAttributes || nonceCaller || nonceTPM || cpHash || cc`。
4. 升级固件前调用 `checkFirmwareVersion()`，候选版本低于计数器即返回
   `kRollback`；持久化镜像恢复时的计数器倒退由 `restore()` 直接拦截。

## 测试覆盖

- SHA-256（空串/`abc`/多块）与 HMAC-SHA256 RFC 4231 已知答案
- 策略摘要错序、不完整策略、PCR 陈旧摘要与 PCR 篡改拦截
- 旧会话/旧 nonce 重放、伪造 HMAC、保留会话重入与策略重置
- 计数器单调递增、固件版本回滚门限、快照恢复倒退拦截、计数器禁裸写
- DA 失败计数、锁定冷却、冷却后恢复与 `NO_DA` 豁免
- ORDERLY 掉电回滚/提交持久化、AUTHWRITE HMAC 会话与 `PolicyNV` 算子
