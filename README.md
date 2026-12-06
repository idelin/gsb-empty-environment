嵌入式引导加载器验证 U-Boot FIT（Flattened Image Tree）镜像时，攻击者常借畸形扁平设备树（FDT）或伪造配置节点绕过安全启动链。请用 C++17 纯标准库实现可嵌入引导验证层的 FIT/FDT 防篡改校验库，供可信启动加载器调用。

库须解析大端序 FDT 头部（魔数 `0xD00DFEED`、`totalsize`、`off_dt_struct`、`off_dt_strings`、`off_mem_rsvmap`、`size_dt_strings`、`size_dt_struct`），遍历 `FDT_BEGIN_NODE`/`FDT_PROP`/`FDT_END_NODE`/`FDT_NOP`/`FDT_END` 令牌流，提取 `/images` 子镜像与 `/configurations` 签名节点及引用关系。

深层安全不变量：
1. 结构与字符串块边界：校验 4 字节对齐、无符号加法防回绕、节点与属性名空终止且落于 `size_dt_strings` 内，阻断两块重叠或未闭合节点。
2. 签名覆盖范围防走私：当公钥策略标记 `required = "conf"` 时，必须确认被选配置节点及引用的全部 `kernel`/`ramdisk`/`fdt` 镜像均纳入 `hashed-nodes`/`hashed-strings` 区间；存在同名重复节点、隐藏属性或哈希覆盖外配置混入时立即拒绝。
3. 防回滚与验签：结合设备基线校验 `anti_rollback_version` 拒绝降级镜像，内置标准 SHA-256 并通过注入的验签回调完成签名核验。

产出头文件、源码、构建配置与单元测试，覆盖合法多配置 FIT 验证，以及同名节点遮蔽、哈希覆盖缺口、字符串表越界、版本回滚与节点深度失衡的阻断。
