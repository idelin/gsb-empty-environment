工业物联网（IIoT）消息代理网关在接入不可信终端的 MQTT 5.0 原始二进制控制报文时，需要防止恶意客户端利用畸形变长字节整数（Variable Byte Integer）、非法 UTF-8/NUL 主题名注入、重复属性（Properties）覆盖安全参数、主题别名（Topic Alias）越界或切换绑定绕过发布 ACL，以及在授权撤销后借遗嘱消息（Will Message）延迟触发权限漂移越权发布。请在当前仓库中实现一个可导入的 Go 包（零外部依赖，仅使用 Go 标准库）：

1. **MQTT 5.0 固定头、变长整数与属性段严格解码**：实现最多 4 字节的 MQTT 5.0 Variable Byte Integer 解码器（拒绝超过 4 字节、非最短编码或解码值超过 `268,435,455`）；解析 `CONNECT`、`PUBLISH`、`SUBSCRIBE`、`UNSUBSCRIBE`、`DISCONNECT`、`AUTH` 固定头与保留标志位（例如 `SUBSCRIBE` 低 4 位必须精确为 `0b0010`，`PUBLISH` `QoS==3` 或 `QoS==0 && DUP==1` 必须立即判协议错误）；严格解析 MQTT 5.0 Properties 段，校验属性总长不越界、禁止出现规范不允许重复的属性 ID（如 `Session Expiry Interval`、`Topic Alias`、`Maximum Packet Size` 重复注入），并校验所有 UTF-8 字符串不包含 `U+0000`、代理项（Surrogates）或控制字符。
2. **Topic Alias 状态机与跨租户主题通配符 ACL 隔离验证**：校验 `PUBLISH` 主题名绝不能包含通配符 `+`/`#`，校验 `SUBSCRIBE` 主题过滤器中 `#` 仅允许位于末尾且独占一层、`+` 必须独占一层（拒绝 `a/b#`、`a/+b`、`#/` 等畸形过滤器）；维护每条连接的 `Topic Alias -> Topic Name` 映射表（严格限制 `1 <= alias <= server_topic_alias_maximum`，拒绝 `alias == 0` 或引用未注册别名，且在收到空主题名 + 合法别名时回查已绑定主题并再次执行当前实时 ACL 校验，防止先绑定后改权限的绕过）。
3. **Will Message 遗嘱发布权限复核与连接会话隔离**：解析 `CONNECT` 中的 Will Topic、Will Properties（含 `Will Delay Interval`）与 Will Payload，强制在连接建立时与异常断连触发遗嘱发布时执行双重 ACL 校验（若客户端权限在会话期间被撤销，遗嘱触发时必须拦截发送，阻断权限漂移攻击）；禁止普通租户订阅或发布 `$SYS/#` 及其他租户前缀主题。

交付 Go 包源码与 `go test` 单元测试，覆盖合法 MQTT 5.0 连接/别名发布/订阅、非最短变长整数与重复属性拒绝、畸形通配符过滤器拦截、`Topic Alias=0`/越界拒绝、权限撤销后遗嘱发布拦截及 `$SYS/` 越权阻断等攻防用例。
