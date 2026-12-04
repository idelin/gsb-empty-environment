# WAPI 安全帧库（C++17，零外部依赖）

面向无线网关宿主的可嵌入 WAPI（GB 15629.11）链路保护库，仅依赖 C++17 标准库。
内置标准 SM4（GB/T 32907-2016）分组密码、SM4-OFB 机密性模式与 SM4-CBC-MAC
完整性模式，覆盖 WAI 控制面分片重组与 WPI 数据面包号防重放。

## 目录结构

```
include/wapi/
  types.hpp     公共类型、错误码、协议常量
  uint128.hpp   可移植 128 位包号（大端序列化、比较、步进）
  sm4.hpp       SM4 分组密码（128 位密钥/分组）
  modes.hpp     SM4-OFB 与 SM4-CBC-MAC、常量时间比较
  wai.hpp       WAI（EtherType 0x88B4）解析、重组、状态机
  wpi.hpp       WPI 帧解析、密钥表、PN 状态机、加解密与 MIC
src/            对应实现
tests/          零依赖断言框架与 18 个单元测试
```

## 构建与测试

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

若宿主 `/usr/bin/ar` 受 xcode-select 限制，可显式指定命令行工具链：

```sh
CLT=/Library/Developer/CommandLineTools/usr/bin
cmake -S . -B build \
  -DCMAKE_CXX_COMPILER=$CLT/clang++ \
  -DCMAKE_AR=$CLT/ar -DCMAKE_RANLIB=$CLT/ranlib
```

## SM4 正确性

S 盒按标准代数构造 `S(x)=A·inv(A·x+c)+c` 在 GF(2⁸)
（不可约多项式 `x⁸+x⁷+x⁶+x⁵+x⁴+x²+1`）上生成，并通过国家算法测试向量：

```
key/plain = 0123456789ABCDEFFEDCBA9876543210
cipher    = 681EDF34D206965E86B3E94F536E4246   （KAT PASS）
```

## WAI 控制面安全策略

- 解析版本、类型、子类型（鉴别激活 / 接入鉴别请求响应 / 单播密钥协商 /
  组播密钥通告）、报文序号、分片序号与更多分片标志。
- 分片必须从 0 开始严格连续到达；重复或回退的分片序号判为**重叠走私**，
  跳号判为**乱序伪造**，上下文随即清除。
- 每个分片携带 16 字节挑战随机数 + 16 字节密钥标识，全部分片必须一致，
  不一致返回绑定错误并丢弃重组上下文。
- 子类型状态机强制 `激活 → 接入鉴别请求/响应 → 单播协商 → 组播通告`，
  任何越级跃迁被拒绝，防止密钥协商降级。
- 新报文序号必须严格大于上一个已完成序号，等值为重放，更小为回退。
- 限制最大重组字节数与分片数，抵御内存耗尽攻击。

## WPI 数据面安全策略

- 解析 18 字节帧头：KeyIdx（5 位索引 + 组播标志位）、保留字节、128 位 PN。
- 保留字节非零、未知 KeyIdx 直接拒绝；密钥需显式安装。
- 单播 PN 按方向划分奇偶空间，且严格以步长 2 递增；组播 PN 以步长 1 递增。
- 接收端拒绝 PN 回退、等值重放、奇偶越界与非约定步进；MIC 先于状态更新校验，
  非法帧无法污染防重放窗口。
- 密钥切换后各 KeyIdx 独立维护 PN 状态，旧帧重放仍被拦截。
- SM4-OFB 以 16 字节 PN 作为 IV 生成密钥流；SM4-CBC-MAC 覆盖 WPI 帧头、
  外层帧头长度与帧头、密文，绑定 KeyIdx/PN/帧头/载荷，标签常量时间比较。

## 测试覆盖

- SM4 国家 KAT、错误密钥长度、OFB 非整块长度对称往返、CBC-MAC 确定性与敏感性。
- WPI 单播/组播加解密往返、奇偶方向、步长、保留位、未知密钥、密钥切换重放、
  篡改 MIC、PN 回退。
- WAI 有序重组、单分片、重叠/跳号、跨分片绑定篡改、状态机、版本/保留位、序号重放。
