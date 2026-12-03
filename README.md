核心路由器、防火墙与数据中心交换机通过 TACACS+（RFC 8907）向集中式 AAA 服务器执行运维登录认证与逐条命令授权。对抗场景下，攻击者常置位头部 `TAC_PLUS_UNENCRYPTED_FLAG`（`0x01`）诱发明文降级、篡改 `seq_no` 奇偶性或迫使 8 位序号回绕导致密钥流复用、在 `AUTHOR` 参数列表注入越权 `priv_lvl` 或重复 `cmd` 绕过命令白名单，或重放历史 `session_id`。为该 AAA 服务端宿主编写零外部依赖的 C++17 TACACS+ 协议状态机与仲裁库，哈希回调由调用方注入。

核心协议与安全不变量：
1. **12 字节大端头校验与防明文降级**：解析 `major_version`（必为 `0xC`）、`minor_version`（`0x0`/`0x1`）、`type`（`AUTHEN=1`、`AUTHOR=2`、`ACCT=3`）、`seq_no`（客户端奇数、服务端偶数）、`flags`、非零 32 位 `session_id` 与精确匹配负载的 `length`（受策略上限约束）。策略禁明文时凡 `flags` 置位 `0x01` 立即拦截，拒绝未定义保留位。
2. **RFC 8907 流混淆与 `seq_no` 防回绕**：按 `MD5(session_id || shared_secret || version || seq_no [|| prev_pad])` 迭代生成伪随机流执行解混淆；同会话强制 `seq_no` 从 1 起按步长 2 递增，拒绝乱序、重放或达到 `0xFF` 后回绕（强制终止防密钥流复用），并记录近期 `session_id` 防跨连接重放。
3. **`AUTHEN` 认证流与 `AUTHOR` 授权越权拦截**：解码 `AUTHEN START/CONTINUE/REPLY` 与 `AUTHOR REQUEST/REPLY`，核对 `user_len`/`port_len`/`rem_addr_len`/`arg_cnt` 变长总和精确匹配正文边界；校验 `priv_lvl` 处于 `0..15` 且不超过账号认证授予的最高权限；解析 `arg[i]` 的 `key=value`/`key*value` 列表，禁止重复 `cmd` 键与控制字符，对照调用方角色策略拦截未授权 `cmd` 及高危 `cmd-arg`。

工程随附 CMake 配置与 C++17 单测，覆盖认证授权全流程、明文降级阻断、`seq_no` 奇偶错误与 `0xFF` 回绕、重复 `session_id` 重放、`priv_lvl` 提权及重复 `cmd` 遮蔽攻击。
