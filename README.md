专用集群通信基站安全网关宿主在解封装无线链路控制帧前，需要嵌入一套供宿主调用、仅依赖 C++17 标准库的 ETSI EN 300 392-7 TETRA 空中接口加密（AIE）校验与密钥状态机库（配套 CMake 与 CTest）。组件解析大端序链路安全头与密钥管理 PDU，维护 Class 2（静态密钥 SCK）与 Class 3（派生密钥 DCK、组密钥 GCK、通用密钥 CCK）的层级生命周期与密钥序号（SCKN/GCKN）映射，并内置流密码加解密原语与 HMAC-SHA-256 完整性校验。每次帧处理须严格依据超帧号（HN）、多帧号（MN）、帧号（FN）、时隙号（SN）与上下行方向位派生唯一时隙初始向量，确保密钥切换在规定帧边界原子生效。安全裁决须阻断 Class 3 强制信道上的明文或 Class 2 降级帧、已撤销旧密钥号的重放、上下行方向反射及超帧号回滚，并通过单元测试验证时隙 IV 派生、密钥号轮换与降级重放拦截。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
cd build && ctest --output-on-failure
```

## 组件结构

- `include/tetra_aie/types.hpp` — 方向位、安全等级、密钥类型与时隙地址（HN/MN/FN/SN/dir）。
- `include/tetra_aie/sha256.hpp` — SHA-256 与 HMAC-SHA-256（仅标准库）。
- `include/tetra_aie/iv.hpp` — 时隙 IV 派生：HN(16)‖MN(8)‖FN(8)‖SN(8)‖方向位 的域分离哈希，上下行永不共享密钥流。
- `include/tetra_aie/stream_cipher.hpp` — SHA-256 计数器模式流密码原语（加解密对称）。
- `include/tetra_aie/security_header.hpp` — 大端序链路安全头（版本/等级/密钥类型/密钥号/标志 + 16 字节截断 MAC）解析与序列化。
- `include/tetra_aie/key_store.hpp` — 密钥层级状态机：Provisioned → Active → Retired → Revoked；KMM PDU（provision/revoke）解析；Class 3 会话密钥由活跃 CCK 对 DCK/GCK 做 HMAC 派生（MGCK 类比）；`onFrameBoundary()` 在规定帧边界原子切换密钥。
- `include/tetra_aie/gateway.hpp` — 接收侧安全裁决网关：明文/降级拦截、方向反射检查、超帧号回滚与时隙重放拦截、撤销密钥拦截、HMAC-SHA-256 完整性校验（MAC 绑定时隙 IV）与解密。

## 宿主调用流程

1. 以接收方向与信道策略构造 `tetra::SecurityGateway`。
2. 通过 `applyKmmPdu()` 注入密钥管理 PDU（供应/撤销）。
3. 每帧调用 `processFrame(slot, frame)`，依据返回的 `Verdict` 决定是否放行 RLC 解封装。

注意：组件假设帧按 TDMA 顺序到达；每方向维护单调时隙游标，乱序帧按重放拒绝。
