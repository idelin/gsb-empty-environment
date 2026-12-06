OpenPGP Card v3.4 规范借三级口令——用户口令 `PW1`（区分 `0x81` 签名与 `0x82` 解密/认证）、管理员口令 `PW3` 及重置码 `RC`——配合 `DO 0xC4`、`KDF-DO`（`0xF9`）与触控策略（UIF）管控 `PSO:CDS`、`PSO:DECIPHER` 和 `INTERNAL AUTHENTICATE`。请用纯 C++17 标准库实现可嵌入虚拟智能卡与安全中间件的 OpenPGP Card v3.4 状态机，供 ISO 7816 APDU 分发层调用。

状态机按大端序编解码 APDU（`VERIFY 0x20`、`CHANGE 0x24`、`RESET RETRY 0x2C`、`PUT DATA 0xDA`、`PSO 0x2A`、`INT AUTH 0x88`、`TERMINATE DF 0xE6`、`ACTIVATE 0x44`）及 TLV（`DO 0xC4` 含单次签名标志与三组试错计数、`DO 0xF9` 含算法/迭代/独立 Salt），纯 C++17 自实现 SHA-256、Iterated-and-Salted S2K 与常量时间比对。

核心认证不变量：
1. 三口令正交与单次失效：`PW1(0x81)` 仅授权 `PSO:CDS`，且 `DO 0xC4[0]==0x00` 时每次签名成功自动撤销 `0x81`；`0x82` 仅授权解密与内部认证，严禁越权签名或修改 `PW3` 保护对象。
2. 先减后验与永久熔断：`VERIFY` 失败先持久化减计数，成功才重置；`PW1` 归零仅可用未锁死 `PW3`/`RC` 经 `0x2C` 解锁，`PW3` 归零则永久管理锁死，仅 `TERMINATE DF` 全擦私钥可重置。
3. `KDF-DO` 防降级与下限：启用 `KDF-DO` 后拒收明文回退或短口令，强制 `PW1 >= 6`、`PW3 >= 8` 字节。
4. UIF 不可逆硬化：UIF 置 `0x02`（永久强制）后禁止 `PW3` 降回 `0x00`/`0x01`，缺注入触控确认返回 `0x6985`。

附带纯 C++17 源码、构建脚本与单元测试，验证正交隔离、单次撤销、`PW3` 永久锁死、`KDF-DO` 防降级及 UIF 不可逆策略。
