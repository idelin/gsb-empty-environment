主机入侵检测与远程证明系统需要离线验证 Linux 内核导出的 `/sys/kernel/security/ima/binary_runtime_measurements` 原始二进制度量日志，防止攻击者利用模板数据长度溢出、伪造全零违例项（ToMToU / Open-Writers）、恶意路径名注入或篡改中间文件摘要欺骗 PCR-10 完整性度量链。请在当前仓库中实现一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，自行实现 SHA-1 与 SHA-256，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

1. **IMA 二进制度量日志逐条严格解析**：按 Linux 内核 IMA 二进制格式顺序解析每条记录：`uint32_le pcr`（通常为 10，支持 0–23）、20 字节 `template_digest`（SHA-1）、`uint32_le template_name_len`、模板名字符串（完整支持 `ima-ng` 与 `ima-sig`，拒绝未知/空模板名或非 ASCII 控制字符）、`uint32_le template_data_len` 及对应长度的 `template_data` 原始字节；严格防范 32 位长度整数溢出、截断与尾部残留字节。
2. **`ima-ng` 与 `ima-sig` 模板字段解包及完整性重算**：按长度前缀格式从 `template_data` 解析 `d-ng`（格式为 `<alg>:\0` + 原始摘要字节，校验算法名如 `sha256:`/`sha1:` 与摘要长度严格匹配）、`n-ng`（以 `\0` 结尾的路径名，拒绝含嵌入 NUL 字节的截断路径欺骗）及 `ima-sig` 的 `sig` 原始签名字段；计算 `SHA-1(template_data)` 并与记录头中的 `template_digest` 逐字节比对（若 `template_digest` 为全零 20 字节，仅当该条记录明确符合内核 `time_of_measure-time_of_use` 或 `open_writers` 违例事件格式时记为 **ToMToU 安全违例告警**，并将扩展值按内核规范置为全 `0xFF` 20 字节，绝不允许普通文件借全零摘要逃避校验）。
3. **PCR-10 哈希链重放与文件策略白名单审计**：按 `PCR_new = SHA-1(PCR_old || effective_template_digest)` 重放完整日志并与外部给定的 TPM Quote PCR-10 期望值比对；同时对照传入的合法可执行/配置基线哈希表（路径 → 期望 SHA-256）及禁止执行路径规则，识别任何未授权二进制执行、同名文件哈希漂移、ToMToU 并发写入违例或重复路径恶意替换。

交付头文件、源码、构建配置与单元测试，覆盖合法 `ima-ng`/`ima-sig` 链重放、单条 `template_data` 篡改导致的模板哈希与 PCR-10 失配、伪造全零摘要绕过 vs 真实 ToMToU 全 `0xFF` 扩展处理、嵌入 NUL 路径欺骗及长度字段整数溢出等攻防测试。
