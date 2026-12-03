数据中心机密计算 BMC 与硬件入网认证宿主校验裸金属设备上报的 TCG DICE（Device Identifier Composition Engine）分层证明链时，须确认从根秘密经各级固件派生的复合设备标识符（CDI）与 X.509 证明链完整可信。攻击者若将某级固件回滚至低安全版本号（SVN）、在生产设备激活 `debug`/`recovery` 标志位、将 `tcg-dice-TcbInfo` 设为非关键扩展诱使解析器跳过，或伪造 `layer` 跳层，便能突破入网策略。为该宿主实现零第三方依赖的 C++17 DICE 核验库，密码回调由调用方注入。

核心功能与安全不变量：
1. **分层 CDI 派生链与用途隔离**：针对起始 `CDI_0` 及各阶段度量序列，经注入的 HKDF-SHA-384 回调复算 `CDI_{i+1} = HKDF-Expand(HKDF-Extract(salt, CDI_i), info)`，严格隔离 `CDI_Attest` 与 `CDI_Seal` 域标签，防止证明与密封密钥混用。
2. **严格 DER 与 DICE 扩展解码**：实现 DER 规范解析（拒绝不定长、非最短长度与非法位串），核验证书链签名、`BasicConstraints` 与 `KeyUsage`；强制解析 `tcg-dice-TcbInfo`（`2.23.133.5.4.1`）与 `tcg-dice-MultiTcbInfo`（`2.23.133.5.4.5`），提取 `vendor`、`model`、`version`、`svn`、`layer`、`fwids`（`hashAlg`、`digest`）、`flags`（`notConfigured`/`notSecure`/`recovery`/`debug`）及 `flagsMask`。若未标 `critical = TRUE` 或含未知 `critical` 扩展则立即拒收。
3. **固件防回滚与层级单调性**：核验链上 `layer` 严格递增（`layer_{i+1} > layer_i`），禁止跳层倒序；校验 `svn >= min_svn[layer]` 阻断降级；核验 `fwids` 仅用 SHA-256/384/512 且精确命中 `(layer, svn)` 基线白名单。
4. **安全模式标志位强制拦截**：按 `flagsMask` 与 `flags` 判定有效位，生产策略下任一级激活 `debug`、`notSecure`、`notConfigured` 或 `recovery` 均拒绝入网。

仓库配备 CMake 工程与 C++17 单元测试，覆盖合法三级证明链与 CDI 复算、非 `critical` 扩展、`layer` 乱序、低 `svn` 回滚、`FWID` 篡改及生产策略阻断 `debug` 标志位。
