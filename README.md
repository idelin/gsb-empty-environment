为全球路由安全 RPKI 信任仓库校验引擎实现可导入的 Go RPKI 签名对象（RFC 6488）与 Manifest（RFC 9286）防回滚校验包（仅使用 Go 标准库、零第三方依赖，供仓库同步服务调用）：
1. 按 ITU-T X.690 DER 严格规则解码 RFC 6488 / RFC 5652 SignedData 封装及 Manifest eContentType（OID 1.2.840.113549.1.9.16.1.26），拒绝不定长编码、非规范长度、SET OF 顺序违规及外层尾部垃圾字节；核验内嵌 EE 证书有效期与公钥签名，并确认 SignedAttributes 中的 messageDigest 与实际 eContent 的 SHA-256 摘要完全一致。
2. 按 RFC 9286 解析 Manifest eContent（version=0、非负大整数 manifestNumber、thisUpdate/nextUpdate 时间窗、SHA-256 算法标识与 fileList 文件名及哈希列表），严格拦截含路径分隔符或 .. 的恶意文件名、重复文件名、缺失托管文件以及实际文件 SHA-256 与清单不符的篡改。
3. 实现按颁发者密钥标识（AKI）隔离的 Manifest 防回滚与防冻结状态机：校验新到达 Manifest 的 manifestNumber 严格大于已提交版本且 thisUpdate 不得倒退，拒绝过期清单（当前时间晚于 nextUpdate）与旧序列号重放攻击。
提供完整的 go test -race 单元测试，覆盖合法 DER SignedData 与 Manifest 全链校验、非规范 DER 与摘要篡改拒收、路径遍历文件名与文件哈希失配拦截、manifestNumber 回滚与过期清单阻断及并发仓库更新安全。
