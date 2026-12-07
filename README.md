# Calypso AES-128 Secure Session Library

面向城市轨道交通闸机 SAM 控制宿主的纯 C++17、零外部依赖 Calypso
（CEN EN 1545 Rev 3.1 场景）安全会话认证参考库。库内包含 AES-128、
AES-128-CBC、AES-128-CMAC、ISO/IEC 7816-4 APDU 编解码、二级密钥分散、
连续 CMAC 会话棘轮、事务暂存/原子提交/回滚，以及可直接运行的模拟票卡和
36 个单元/攻击回归测试。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/calypso_basic_example
```

也可以不使用 CMake，直接用 clang++/g++ 编译全部测试：

```bash
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Iinclude -Itests \
  tests/test_main.cpp tests/test_crypto.cpp tests/test_apdu.cpp \
  tests/test_diversification.cpp tests/test_ratchet.cpp \
  tests/test_session.cpp tests/test_attacks.cpp \
  src/*.cpp -o build/calypso_tests
./build/calypso_tests
```

当前仓库已在 AppleClang 21、CMake 4.2.1 下验证：

- `36 / 36` 单元测试通过；
- AddressSanitizer + UndefinedBehaviorSanitizer 全量测试通过；
- CMake/CTest 构建与 `calypso_basic_example` 运行通过。

若 macOS 的 `/usr/bin/ar` 是未配置 Xcode 的 `xcode-select` 垫片，可在
CMake 配置时指定 Command Line Tools 的真实归档器：

```bash
cmake -S . -B build/cmake \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

## 目录结构

- `include/calypso/crypto.hpp`：AES-128 ECB 块运算、CBC、`0x80` 填充、CMAC。
- `include/calypso/apdu.hpp`：命令/响应 APDU 与 SW 常量、长短 Le/Lc 编解码。
- `include/calypso/diversification.hpp`：主密钥 → `K_card` → `K_sess` 两级派生。
- `include/calypso/ratchet.hpp`：按精确线序输入的链式 CMAC 棘轮与 Close MAC。
- `include/calypso/transaction.hpp`：写操作暂存缓冲区及 Active/Committed/RolledBack 状态。
- `include/calypso/record_store.hpp`：固定长度记录文件、Update/Append/Decrease 模型。
- `include/calypso/session.hpp`：SAM 宿主会话状态机和高层记录 API。
- `include/calypso/card_emulator.hpp`：端到端测试/示例使用的参考票卡端点。
- `include/calypso/transport.hpp`：生产环境适配 PC/SC 或 SAM 驱动的传输接口。
- `tests/`：密码已知向量、APDU、分散、棘轮、原子事务和攻击回归测试。
- `examples/basic_session.cpp`：完整扣款/更新/提交示例。

## 协议剖面

本库将题目要求的安全会话固定为可审计的 AES-128 线格式。生产接入正式
CEN EN 1545 卡片时，可保留会话状态机、棘轮、事务和 APDU 层，仅替换或适配
目标卡片的精确 KDF、KIF/KVC 密钥体系与文件/P1/P2 编码。

| 阶段 | CLA | INS | P1/P2 | 命令数据 | 响应数据 |
| --- | --- | --- | --- | --- | --- |
| Open Secure Session | `0x80` | `0x8A` | `KIF/KVC` | 8 字节 SAM 挑战 | `CardChallenge(8) || KIF || KVC || OpenMAC(16)` |
| Read Record | `0x80` | `0xB2` | `RecordNo/FileId` | 空，`Le=记录长度` | 记录载荷 |
| Update Record | `0x80` | `0xDC` | `RecordNo/FileId` | 新记录 | `SW1/SW2` |
| Append Record | `0x80` | `0xE2` | `0x00/FileId` | 追加记录 | `SW1/SW2` |
| Decrease Record | `0x80` | `0xD9` | `RecordNo/FileId` | 4 字节大端扣减金额 | `SW1/SW2` |
| Close Secure Session | `0x80` | `0x8E` | `0x00/0x00` | `SAMSessionMAC(16)` | `CardSessionMAC(16) || SW` |
| Abort Secure Session | `0x80` | `0x8C` | `0x00/0x00` | 空 | `SW1/SW2` |

APDU 编解码支持：

- 4 字节头 `CLA/INS/P1/P2`；
- 短 `Lc`、短 `Le`，其中 `Le=0x00` 表示 256；
- 扩展 `Lc/Le` 形式和长度一致性校验；
- 响应帧末尾 `SW1/SW2`；
- ISO/IEC 7816-4 `0x80` 后补零填充及去填充校验；
- 截断、声明长度大于实际数据、尾随非法字节均抛出 `TruncatedApdu/InvalidApdu`。

## 密钥分散与会话棘轮

1. 一级分散：
   `K_card = AES-128-CBC(MK, IV=0, pad80(domain || 0x01 || CardSerial[8]))`
   的最后一个密文块。
2. Open 认证：卡片与宿主用 `K_card` 计算覆盖完整 Open 命令帧和响应前缀的
   `OpenMAC = AES-CMAC(K_card, domain || OpenCommandWire || ResponsePrefix)`。
3. 二级派生：
   `K_sess = AES-CMAC(K_card, domain || 0x02 || CardChallenge[8] || SAMChallenge[8] || KIF || KVC)`。
4. 初始棘轮链绑定完整 Open 命令/响应线帧。
5. 每条 Read/Update/Append/Decrease 的**原始命令字节和原始响应字节**按调用顺序
   输入：

   ```text
   Chain_i = AES-CMAC(K_sess,
       domain || Chain_(i-1) || Sequence_i ||
       U32(CommandLength) || CommandAPDU ||
       U32(ResponseLength) || ResponseAPDU)
   ```

   长度前缀固定帧边界，前链绑定使插入、删减、重排、单字节篡改都会改变最终链。
6. Close 的 SAM 认证码绑定最终链、交换计数和 Close 头；卡片回传的 Card Session
   MAC 再绑定 SAM MAC 与完整 Close 命令帧。双方使用常量时间比较。

## 原子事务与故障处理

- 会话中的写命令成功后只进入 `TransactionBuffer`，不把未提交数据作为已提交记录读取。
- 参考票卡维护 `committed_store_` 与 `staged_store_` 两个镜像；Read 只读取已提交镜像，
  因此会话内 Update/Decrease 后的 Read 仍返回旧值，防止提前读取脏写。
- Close 中 SAM MAC、链棘轮和 Card MAC 全部验证通过后，宿主才将事务标记为
  `Committed`；参考票卡用完整暂存镜像替换已提交镜像。
- 以下任一情况都会清空事务缓冲、发送最佳努力 Abort、清零 `K_sess` 和棘轮状态并进入
  `RolledBack`：APDU 截断/畸形、错误状态字、Open MAC 失败、KIF/KVC 不一致或降级、
  挑战/MAC 重放、转录链不匹配、余额不足等语义错误、传输异常或显式 `abort()`。
- `ReplayGuard` 可在多个 SAM 会话间共享，记录已使用的 Open nonce 和 Close MAC；
  生产部署应按主机安全策略持久化或接入 SAM 安全存储。

## 攻击回归覆盖

测试明确覆盖：

- AES-128 FIPS-197 向量、AES-CBC NIST SP 800-38A 向量、RFC 4493 CMAC 向量；
- 8 字节序列号二级分散的确定性、差异性和主密钥/序列号绑定；
- `KIF/KVC`、卡挑战、SAM 挑战对 `K_sess` 的绑定；
- 多指令棘轮相同线序摘要一致，篡改/删除/重排/响应篡改后链不同；
- 完整成功交易的记录更新、余额扣减、Append 和 Close 原子提交；
- 显式 Abort 与余额不足失败后的宿主缓冲和票卡镜像回滚；
- 会话内提前 Read 不到脏写入；
- 中途篡改 Update APDU、删除 Update APDU、篡改 Close Card MAC 响应、篡改 Open 响应 KVC、截断响应/命令；
- 历史挑战重放、重复 Close MAC、关闭后的历史 Close 帧重放；
- 错误 `K_card` 导致 Open 认证失败并销毁会话密钥。

## 宿主接入示例

实现 `calypso::IApduTransport`，把真实 PC/SC、接触式前端或 SAM APDU 通道接入
`SecureSession`：

```cpp
class PcscApduTransport : public calypso::IApduTransport {
public:
    calypso::Bytes transceive(const calypso::Bytes& command) override {
        // 调用 SCardTransmit，并返回完整 Response APDU（含 SW1/SW2）。
    }
};

calypso::ReplayGuard replay_guard;
calypso::SecureSession session(calypso::SamCredentials{master_key, 1, 1}, &replay_guard);
session.open(transport, options);
session.readRecord(transport, 0x20, 1, 32);
session.updateRecord(transport, 0x20, 1, new_ticket);
session.decreaseRecord(transport, 0x21, 1, 250);
session.close(transport);
```

更完整的可运行流程见 `examples/basic_session.cpp`。

## 安全边界

- 密码实现为独立 AES/CMAC 实现，已通过标准已知向量和 sanitizer；量产闸机应结合
  SAM 硬件密钥存储、安全启动、固件签名和正式认证测试。
- 本库不依赖网络或第三方库；随机数默认使用 `std::random_device`/时钟种子，
  生产环境应通过 `RngFunction` 注入 SAM/硬件随机数。
- `ReplayGuard` 默认是进程内缓存；跨重启抗重放需要宿主提供受保护持久化。
- 真实 Calypso 互操作还需完成应用选择、文件/记录结构、SAM 命令和厂商密钥体系适配。
