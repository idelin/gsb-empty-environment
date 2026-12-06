面向网络接入认证场景，RFC 4764 定义了基于 128 位预共享密钥的 EAP-PSK 四步双向认证协议，并在第三、四步内置 AES-128-EAX 保护信道（`PCHANNEL`）传递认证结果。请用纯 C++17 标准库实现可嵌入认证服务端与客户端协议栈的 EAP-PSK 双向认证状态机，供 EAP 调度层调用。

状态机须按大端序编解码四类报文（`Code`、`Identifier`、`Length`、`Type=47`、`Flags` 含 2 位 `T=0..3` 与 6 位保留位）：`T=0`（`RAND_S || ID_S`）、`T=1`（`RAND_S || RAND_P || MAC_P || ID_P`）、`T=2`（`RAND_S || MAC_S || PCHANNEL`）与 `T=3`（`RAND_S || PCHANNEL`）。纯 C++17 自实现 AES-128 派生 `AK`/`KDK`/`TEK`/`MSK`/`EMSK`，AES-128-CMAC 计算 `MAC_P`/`MAC_S`，以及 AES-128-EAX 保护 `PCHANNEL`（16 字节 `Tag`、32 位 `Nonce`、2 位 `R-flag`、1 位 `E-flag`）。

核心认证不变量：
1. 严格状态序与报文头绑定：拒绝跳步、乱序、非零保留位、零长 `ID_S`/`ID_P` 或失配 `RAND_S`；`PCHANNEL` 的 EAX AAD 须绑定 22 字节 EAP 头与 `RAND_S`，防外部报文头篡改。
2. 常量时间验签与身份绑定：`MAC_P` 覆盖 `ID_P || ID_S || RAND_S || RAND_P`，`MAC_S` 覆盖 `ID_S || RAND_P`，均常量时间比对；任一步失败立即终止且不导出 `MSK`/`EMSK`。
3. `PCHANNEL` Nonce 单调性与 `R-flag` 终态：`T=2`/`T=3` 的 `Nonce` 须严格递增（`0`、`1`）防反射；`R-flag` 为 `DONE_FAILURE` 或非法 `00` 时立即转失败终态并清零派生密钥，仅 `T=3` 通过且 `DONE_SUCCESS` 才导出 `MSK`/`EMSK`。
4. 幂等重传隔离：重复 `Identifier` 仅重发缓存响应，严禁重新生成随机数或重派生密钥。

附带 C++17 源码、构建配置与单元测试，覆盖四步认证与密钥派生、AAD 篡改、`PCHANNEL` Nonce 反射阻断及失败清零。
