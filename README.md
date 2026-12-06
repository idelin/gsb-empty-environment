# gsb::yubi — 纯 C++17 YubiKey AES-128 OTP 离线核验静态库

面向内网堡垒机双因素认证服务的嵌入式静态库：**纯 C++17、零第三方依赖**（仅使用
C++17 标准库），在离线环境完成 YubiKey AES-128 OTP 的严格 ModHex 解码、自研
AES-128 解密、ISO/IEC 13239 CRC-16 剩余值校验、私有 UID 比对，以及按
`(use_ctr, session_ctr)` 元组字典序严格递增的持久化防重放状态机。

## 需求覆盖

- 对 44 字符 ModHex 字符串执行严格字母表 `cbdefghijklnrtuv` 校验与解码，长度或
  表外字符返回明确错误码（`InvalidOtpLength` / `InvalidModHexChar`，含出错位置）。
- 分离前 6 字节 Public ID 与后 16 字节密文；按 Public ID 查找绑定的 16 字节 AES
  密钥与 6 字节私有 UID（`UnknownPublicId` / `UidMismatch`）。
- 自行实现 AES-128（FIPS-197）解密，还原 16 字节明文结构体：6 字节 uid、2 字节
  小端 use_ctr、3 字节 8Hz 时间戳、1 字节 session_ctr、2 字节随机数、2 字节 CRC-16。
- 按 ISO/IEC 13239（HDLC CRC-16，反射多项式 `0x8408`、初值 `0xFFFF`）验证整帧
  CRC 剩余值等于 `0xF0B8`（`CrcMismatch`）。
- 持久化维护每枚令牌的 `(use_ctr, session_ctr)`，强制元组字典序严格递增；重放返回
  `CounterReplay`，克隆/计数器回退返回 `CounterRollback`；任何失败都拒绝推进状态。
- 附带 `build.sh` 构建脚本、CMake 工程、命令行工具、嵌入示例与 19 个单元测试用例
  （500 项断言），覆盖正常推进、双层计数器重放与损坏密文拒绝。

## OTP 线格式

```
44 个 ModHex 字符 = 12 字符 Public ID（6 字节） + 32 字符密文（16 字节 AES 块）
```

ModHex 字母表下标即 nibble 值：

```
hex nibble: 0 1 2 3 4 5 6 7 8 9 A B C D E F
ModHex    : c b d e f g h i j k l n r t u v
```

解密后的 16 字节明文（多字节整数均为小端）：

| 偏移 | 长度 | 字段 | 说明 |
| --- | --- | --- | --- |
| 0 | 6 | `uid` | 设备私有 UID，须与绑定记录一致 |
| 6 | 2 | `use_ctr` | 非易失使用计数器（uint16 LE） |
| 8 | 3 | `timestamp` | 24-bit、8 Hz 时间戳（LE），库提供 `timestamp_8hz()` |
| 11 | 1 | `session_ctr` | 会话计数器（uint8，0..255） |
| 12 | 2 | `random` | 设备随机数 |
| 14 | 2 | `crc` | CRC-16/ISO-IEC-13239 字段（LE） |

CRC 线格式约定（已用真实令牌向量核实）：CRC 字段存放 `crc16(前 14 字节)` 寄存器值
的**按位取反**（HDLC FCS 约定）小端；接收方对完整 16 字节再跑同一反射 CRC 例程，
剩余值恰好为 `0xF0B8`。库的 `otp_seal_plaintext()` 按此约定封包，可生成与真实硬件
线格式兼容的测试令牌。

## 防重放状态机

- 每枚 Public ID 维护 `CounterState{use_ctr, session_ctr, seen}`，通过
  `IStateStore` 持久化；自带 `InMemoryStateStore` 与 `FileStateStore`。
- 首次观测到的合法 OTP 建立基线（不要求计数器从 0 开始）。
- 之后要求无符号字典序严格递增：
  - `new_use > old_use` → 通过（此时 session 可归零/任意值）；
  - `new_use == old_use` 且 `new_session > old_session` → 通过；
  - 元组完全相等 → `CounterReplay`（精确重放/计数器位置复用）；
  - `new_use < old_use`，或同 use 层 `new_session < old_session` →
    `CounterRollback`（克隆或旧令牌导致的计数器倒退）。
- 校验流水线顺序：长度/字母表 → ModHex 解码 → Public ID 绑定查找 → AES 解密 →
  CRC 剩余值 → UID 比对 → 读取持久化状态 → 计数器策略 → 持久化新状态。
  任一环节失败都不写入状态；状态记录损坏或持久化失败返回 `StateStoreError`（fail-closed）。
- `Verifier::verify()` 内部加锁，可被认证服务多工作线程共享。

## 目录结构

```
CMakeLists.txt              CMake 工程（静态库 + ykotp + 示例 + 测试）
build.sh                    一键构建/测试/冒烟脚本（POSIX sh）
include/gsb/yubi_otp/       公开头文件（库 API）
  error.hpp                 错误码枚举与中英文描述
  types.hpp                 线格式常量与类型别名
  hex.hpp                   十六进制编解码（header-only）
  modhex.hpp                严格 ModHex 解码/编码
  crc16.hpp                 ISO/IEC 13239 CRC-16 与 0xF0B8 剩余值校验
  aes128.hpp                自研 AES-128（FIPS-197）
  otp.hpp                   明文结构体解析/封包与小端辅助
  state_store.hpp           IStateStore / 内存存储 / 文件存储
  verifier.hpp              TokenBinding / VerifyResult / Verifier
  yubi_otp.hpp              聚合头
src/                        上述模块实现（零第三方依赖）
tests/test_yubi_otp.cpp     单元测试（自带轻量框架，无第三方测试库）
tools/ykotp.cpp             命令行工具 parse / verify / gen
examples/basic_verify.cpp   嵌入式接入最小示例
```

## 构建与测试

要求 C++17 编译器（Apple Clang / Clang / GCC）与 CMake ≥ 3.16（及 make 或 ninja）。

```sh
./build.sh              # Release 构建 + ctest + 真实向量冒烟
./build.sh debug        # Debug 构建
BUILD_DIR=build-out CXX=clang++ ./build.sh
```

等价的手动流程：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/yubi_otp_tests          # 直接运行（支持子串过滤用例名）
```

产物：`build/libyubi_otp.a`（嵌入式静态库，已开启 PIC）、`build/yubi_otp_tests`、
`build/ykotp`、`build/basic_verify`。

> macOS 环境若 `/usr/bin/ar` 是失效的 xcode-select 垫片（无活动开发者目录），
> `build.sh` 与 `CMakeLists.txt` 会自动探测并改用
> `/Library/Developer/CommandLineTools/usr/bin/ar|ranlib`。

## 嵌入用法

```cpp
#include "gsb/yubi_otp/yubi_otp.hpp"
using namespace gsb::yubi;

// 生产环境建议把状态目录放到堡垒机持久化分区，或实现 IStateStore 对接 KV/Flash/DB。
auto store = std::make_unique<FileStateStore>("/var/lib/bastion/yubi-state");
Verifier verifier(std::move(store));

TokenBinding binding;
hex_decode_fixed("ecde18dbe76fbd0c33330f1c354871db", binding.aes_key);
hex_decode_fixed("8792ebfe26cc", binding.private_uid);
// binding.public_id 为注册时记录的 6 字节 Public ID（OTP 前 12 个 ModHex 字符解码）。
verifier.bind(binding);

const VerifyResult result = verifier.verify(otp_text);  // 恰好 44 字符
if (result.accepted) {
  // result.otp.use_ctr / session_ctr / timestamp_8hz() / random
  // result.state_after 为已持久化的新水位
} else {
  // result.error 枚举；result.error_name() 稳定短名；result.message() 中文说明；
  // result.error_offset 为 ModHex 非法字符下标
}
```

绑定信息（AES 密钥、私有 UID）由令牌注册/密钥管理流程安全下发，库不负责密钥分发。

## 命令行工具

```sh
ykotp parse  <AES_KEY_HEX_32> <OTP>
    # 解密并打印明文字段与 CRC 剩余值（诊断用；兼容 44 字符标准与 40 字符演示向量）
ykotp verify <bindings-file> <state-dir> <OTP_44>
    # 完整核验 + 持久化状态机；接受退出码 0，拒绝退出码 2，用法/IO 错误 64
ykotp gen <AES_KEY_HEX_32> <UID_HEX_12> <PUBLIC_ID_MODHEX_12> \
          <use_ctr> <session_ctr> [timestamp_24] [random_HEX_4]
    # 构造一枚线格式合法的测试 OTP
```

绑定文件每行一条记录，`#` 开头为注释，Public ID 字段接受 12 个 ModHex 字符或
12 个十六进制字符：

```text
cccccccccccc 00112233445566778899aabbccddeeff 010203040506
```

## 错误码

| 错误码 | 含义 |
| --- | --- |
| `Ok` | 核验通过且状态已推进 |
| `InvalidOtpLength` | OTP 不是恰好 44 字符（`error_offset` 为实际长度） |
| `InvalidModHexChar` | 含严格字母表之外字符（`error_offset` 为首错下标） |
| `InvalidHex` / `InvalidArgument` | 工具/API 参数格式或长度非法 |
| `UnknownPublicId` | Public ID 未绑定任何令牌 |
| `UidMismatch` | 解密 UID 与绑定私有 UID 不一致 |
| `CrcMismatch` | CRC 剩余值 ≠ `0xF0B8`（密文损坏或密钥错误） |
| `CounterReplay` | `(use_ctr, session_ctr)` 与已接受元组完全相同 |
| `CounterRollback` | 元组字典序回退（克隆/旧令牌） |
| `StateStoreError` | 状态持久化读写/完整性校验失败（fail-closed） |
| `InternalError` | 库内部错误 |

## 测试覆盖

`tests/test_yubi_otp.cpp` 为自带轻量框架的单文件测试（`./build/yubi_otp_tests`）：

- ModHex 字母表映射、自解码向量 `cbde...uv → 0123456789abcdef`、17 种表外字符 ×
  7 个位置拒绝、43/44/45 长度边界、确定性随机往返与编码规范性。
- AES-128 两组 FIPS-197/SP800-38A 已知答案向量（含解密方向）、密钥调度复用与
  随机块加解密往返。
- CRC-16 `"123456789"` 寄存器原值 `0x6F91`（标准 xorout 后 `0x906E`）、
  封包帧剩余值恒为 `0xF0B8`。
- 真实 YubiKey 金标准向量字段级断言（见下），并将真实密文块包装进 44 字符 OTP
  走完整 `Verifier` 端到端流程与重放拦截。
- 计数器纯策略与正常推进序列 `(1,0)→(1,1)→(2,0)→(2,1)→(3,255)→(4,0)`。
- 双层计数器重放：精确重放、会话层旧令牌、use 层旧令牌、同元组异随机载荷；
  预置高水位 `(10,5)` 的克隆回退三连判。
- UID 不匹配不建立状态基线；未知 Public ID；输入校验错误码与偏移。
- 密文区字符篡改与 CRC 字段确定性破坏均返回 `CrcMismatch`，且状态不推进，
  随后合法高计数器令牌仍可通过。
- 明文字段边界（`use=0xFFFF`、`session=0xFF`、24-bit 时间戳 `0xFFFFFF`）。
- `FileStateStore` 跨 Verifier 实例恢复水位、17 字节记录 CRC 损坏 fail-closed、
  记录缺失视为首次、持久化路径被阻塞报错；绑定表 CRUD 与空存储注入兜底。

## 金标准向量

来自公开文档并经多个独立来源交叉确认（Yubico `ykparse` 手册、Ruby `yubikey`
README、Homebrew `libyubikey` 测试、Debian `ykclient` README）：

```text
AES key (hex) : ecde18dbe76fbd0c33330f1c354871db
OTP (40 字符) : dteffujehknhfjbrjnlnldnhcujvddbikngjrtgh
明文 (hex)     : 8792ebfe26cc130030c20011c89f23c8
私有 UID       : 8792ebfe26cc   （ModHex: jikdunvudhrr）
use_ctr        : 19
session_ctr    : 17
timestamp_8hz  : 49712 (raw 30c200)
random         : c89f
CRC 剩余值     : 0xF0B8  PASS
```

该向量验证了自研 ModHex、AES-128 密钥扩展/加解密、CRC 例程与线格式字节序的
整体正确性；NIST AES 向量与 CRC 标准校验值则分别独立锁定算法实现。

## 实现与安全说明

- AES 为常数表驱动的 FIPS-197 软件实现（标准 S 盒/逆 S 盒、Rcon 密钥扩展、
  InvShiftRows/InvMixColumns 完整逆运算），无任何第三方代码或网络访问。
- 所有判定为确定性整数运算；错误路径不触碰持久化状态，避免“拒绝但推进水位”。
- 文件状态记录格式：魔数 `GSY1` + 版本 + Public ID + LE 计数器 + flags +
  CRC-16（共 17 字节）；写入采用同目录临时文件 + 原子 `rename`；加载时校验
  魔数/版本/Public ID/CRC/长度，任何不一致返回 `StateStoreError`。
- 库不负责 AES 密钥与 UID 的分发、存储加密和传输保护；这些应由堡垒机的密钥管理
  设施（如 KMS/HSM/配置加密）承担。
- 当前 AES 实现未做侧信道恒定时间防护；适用场景为离线服务端每令牌单次核验。
  若部署于高安全要求环境，可在此基础上替换为恒定时间实现，API 无需变化。

## 许可

本项目仅依赖 C++17 标准库，可直接以静态库形式链接进内网堡垒机服务。
