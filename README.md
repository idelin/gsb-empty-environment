SCION 下一代互联网边界路由器依据数据包自带的加密路径字段执行转发，若未严格核验逐跳链式 MAC 与 EPIC 验证因子，攻击者即可将不同授权路径段拼接绕过 AS 路由策略。请面向转发面宿主实现可嵌入的 C++17 SCION EPIC 路径认证库，零第三方依赖，仅凭标准库内置 AES-128-CMAC/CBC-MAC。

库须解析 SCION 通用首部、地址首部、标准路径头（含 InfoField 的 C/P 标志、16 位 SegID、32 位时间戳以及各 HopField 的 ExpTime、ConsIngress、ConsEgress 与 6 字节 MAC）与 EPIC 扩展字段（PktID、逐跳验证因子 HVF 及末端 LHVF）。按规范完成跨跳 SegID 异或累加与本 AS 密钥的 HopField MAC 核验，结合 EPIC 扩展密钥校验当前跳 HVF 与目的端 LHVF，并核对路径时间戳有效期及（源地址，PktID）重放过滤器。有效拦截路径段拼接伪造、HopField 乱序调换、过期路径重放、越界入口接口伪造及 EPIC 验证因子篡改。含 CMake 构建与单元测试，验证多段合法路径放行和各类路径欺骗拦截。
