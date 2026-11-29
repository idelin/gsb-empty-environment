为堡垒机 SSH 代理网关实现可导入的 Go 传输层二进制包解析与严格密钥交换状态机包（仅使用 Go 标准库、零第三方依赖，供网关连接处理层直接调用）：
1. 按 RFC 4253 第 6 节实现 SSH v2 二进制包编解码，精确处理 4 字节大端 packet_length、1 字节 padding_length、payload 与 4–255 字节 random_padding 的块对齐约束（明文与 Encrypt-then-MAC 两种模式的长度域界定），在 SSH_MSG_KEXINIT（20）中解析并协商 kex-strict-c-v00@openssh.com 与 kex-strict-s-v00@openssh.com 扩展标识，拒绝超过 35000 字节上限或填充长度越界的畸形帧。
2. 实现防 Terrapin（CVE-2023-48795）前缀截断的严格 KEX 状态机：启用严格模式后，初始密钥交换首个消息必须为 SSH_MSG_KEXINIT，在双方完成 SSH_MSG_NEWKEYS（21）前严禁任何无关消息（如 SSH_MSG_IGNORE、SSH_MSG_DEBUG、SSH_MSG_EXT_INFO）插入；收到或发出 SSH_MSG_NEWKEYS 时强制将对应方向的 32 位包序列号清零重置，拦截中间人删除初始包导致序列号错位的截断攻击。
3. 实现密钥重协商（Rekey）边界与防重放门禁：在 32 位序列号临近溢出或单密钥加密字节数达配置阈值前拒绝继续发送业务包并强制进入 Rekey 态，保证并发多连接状态完全隔离且不发生竞态。
提供完整的 go test -race 单元测试，覆盖正常初始握手与 Rekey 流程、非首包 KEXINIT、KEX 阶段注入 IGNORE/EXT_INFO、NEWKEYS 未清零序列号、非法填充对齐及并发会话隔离等攻防场景。
