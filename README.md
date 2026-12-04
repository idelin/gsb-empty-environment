5G 运营商跨网漫游经 N32-f 接口在归属与拜访 SEPP 间交换信令，中间 IPX 代理可借 JSON Patch 修改指定路由头，但越权改写敏感信令或重放旧补丁会造成鉴权向量泄露与计费欺诈。请为 Go 5G 核心网边缘代理宿主构建仅使用 Go 标准库的可导入 PRINS 安全校验包。

代码须解析 N32-f 保护载荷（reformattedData、dataToIntegrityProtectBlock、dataToIntegrityProtectAndCipherBlock 与 modificationsBlock），利用标准库密码原语完成 SEPP 端到端完整性和加密块校验，并逐条核验 IPX 对 modificationsBlock 附带的 JWS（HMAC-SHA-256/ECDSA-P256）签名。对照协商生效的 Protection Policy 与 Modification Policy 白名单，审查每条 JSON Patch（add/replace/remove）指向的 JSON Pointer，严禁 IPX 触碰 SUPI、鉴权参数等受保护字段或借路径转义绕过策略。结合 securityContextId 与每通道滑动序列号窗口，阻断跨漫游伙伴上下文串用、补丁重放与未签名篡改。附 Go 单元测试验证合法 IPX 改写、越权路径拦截及重放检测。
