运营商二层虚拟专线网关（LCCE）在公网上建立 L2TPv3 隧道时，易遭遇伪造控制报文中断会话、嗅探敏感 AVP 属性或向数据面伪会话注入伪造以太帧。需要为网关隧道子系统实现可嵌入的 C++17 协议安全组件（纯标准库实现，内置 HMAC-SHA256 与 SHA-256），按 RFC 3931 落实控制通道消息认证、AVP 隐藏加解密与数据面 Cookie 强绑定。

控制报文与 AVP 线格式编解码：解析并序列化 L2TPv3 over IP/UDP 控制报文头（T 位必须为 1、L 位为 1、S 位为 1、低 4 位 Version 必须为 3、大端 16 位 Length、大端 32 位 Control Connection ID、16 位 Ns 与 16 位 Nr），以及后续 AVP 列表（M/H 标志位、10 位 Overall Length、16 位 Vendor ID、16 位 Attribute Type 与 Value）。解析器须强制验证每个 AVP 的长度至少为 6 且不超过剩余报文字节、M=1 的未知强制 AVP 必须触发隧道终止告警、Control Connection ID 为 0 仅允许出现在建链首包 SCCRQ 中。

控制面认证与 AVP 隐藏机制：支持 RFC 3931 第 5.4.3 节规定的 Message Digest AVP（Attribute Type 59，含 1 字节 Algorithm ID 与摘要字节）与 Random Vector AVP（Type 36）。在强制认证策略下，除首个携带认证能力协商的 SCCRQ 外，其余控制报文必须携带位于首位 AVP 位置的 Message Digest AVP；计算摘要时将 Message Digest AVP 的摘要区置零，按规范绑定共享密钥、当前报文完整字节与对端在握手阶段交换的 Control Connection Nonce，采用常量时间比对验证，缺失摘要或摘要错误直接丢弃且不推进 Ns/Nr 窗口。对 H=1 的隐藏 AVP，按 RFC 3931 第 5.3 节基于共享密钥、当前属性类型与最近出现的 Random Vector AVP 构造多块哈希掩码链，执行逐块异或加解密并校验首 2 字节明文真实长度（严格小于隐藏载荷净长且填充字节范围合法），禁止在未出现 Random Vector 前解析隐藏 AVP。

序号防重放与数据面 Cookie 校验：控制通道维护 16 位模空间（RFC 1982 半空间比较）的 Ns/Nr 滑动窗口，丢弃过期重放或超窗控制包；数据面解析 L2TPv3 会话头（大端 32 位非零 Session ID 及可选 4 字节或 8 字节 Cookie），按 Session ID 查表常量时间核对分配的 Cookie 值，拦截任意 Session ID 猜测或 Cookie 不匹配的盲注入帧，并支持会话级 Cookie 轮换与旧 Cookie 失效回收。

配套自包含单元测试覆盖控制报文与 AVP 边界解析、Message Digest 防篡改与缺失降级拒收、多块隐藏 AVP 编解码与缺失 Random Vector 拦截、16 位 Ns/Nr 回绕重放防御以及数据面 32/64 位 Cookie 盲注入拦截，在 macOS C++17 下零外部依赖编译通过。

## 实现与验证

组件为 C++17 头文件库，只依赖标准库：

- `include/l2tp_security/crypto.hpp`：SHA-256、HMAC-SHA256、大端编解码和常量时间比较。
- `include/l2tp_security/l2tpv3.hpp`：控制头/AVP 编解码、强制 AVP 告警、RFC 1982 序号窗口、Message Digest、RFC 3931 5.3 风格 SHA-256 隐藏 AVP 掩码链、Random Vector 状态和数据面 Cookie 注册表。
- `tests/test_l2tp_security.cpp`：自包含测试，不依赖 GoogleTest 或其他外部框架。

本实现按任务要求使用 SHA-256 实例化认证与隐藏链：Message Digest 的 Algorithm ID 常量为 `l2tpsec::kDigestAlgorithmHmacSha256`（值 `2`）。摘要先以 `HMAC-SHA256(shared_secret, 0x02)` 派生控制键，再对 `sender_nonce || receiver_nonce || digest_zeroed_message` 计算 HMAC；校验使用常量时间比较，且认证或结构校验失败时不推进序号窗口。

构建与测试：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以直接编译测试：

```bash
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Werror \
  -Iinclude tests/test_l2tp_security.cpp -o "$TMPDIR/l2tp_security_tests"
"$TMPDIR/l2tp_security_tests"
```

嵌入式集成时将 `include/` 加入头文件路径并包含 `<l2tp_security/l2tpv3.hpp>` 即可。典型入口为 `l2tpsec::ControlChannel`、`l2tpsec::HiddenAvpCodec` 和 `l2tpsec::CookieRegistry`；`l2tpsec::L2tpSecurityGateway` 组合控制通道与数据面 Cookie 表。
