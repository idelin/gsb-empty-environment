IPv6 通信对端节点（CN）处理移动节点（MN）发来的 Binding Update 时，若未严格落实 RFC 6275 返回可达性流程（RRP），路径外攻击者便可伪造转交地址（CoA）劫持目标流量。面向 Go 网络协议栈宿主的直接导入，请用纯 Go 标准库实现零外部依赖的 Mobile IPv6 RRP 与绑定认证包。

实现须解析 IPv6 Mobility Header（Next Header=135，涵盖 HoTI、CoTI、HoT、CoT、BU、BA 报文类型及移动选项），基于本地密钥 Kcn 与滚动 Nonce 表派生 Home/Care-of Keygen Token（HMAC-SHA-256/SHA-1 截断 64 位），并在接收 BU 时组合双方 Token 生成绑定管理密钥 Kbm，校验覆盖 CoA、CN 地址与 BU 报文的 Binding Authorization Data 认证选项。严格追踪 Nonce 索引生命周期、Home/Care-of Cookie 绑定及模 65536 序列号偏序，拒收伪造 CoA 重定向、过期 Nonce 重放、跳过双路径验证的越权绑定以及序列号回退报文。通过 Go 单元测试检验完整 RRP 握手、Nonce 轮换过渡与路径外劫持拦截。

## 实现

包名 `mip6rrp`，仅使用 Go 标准库。

- `ParseMobilityMessage` / `ParseHomeTestInit` / `ParseCareOfTestInit` / `ParseHomeTest` / `ParseCareOfTest` / `ParseBindingUpdate` / `ParseBindingAcknowledgement` 处理前序 IPv6 Next Header 135、MH Payload Proto 59、RFC 6275 报文和移动选项。
- `NewCN(Config{Key: Kcn})` 创建有状态通信对端；`HandleHomeTestInit` 与 `HandleCareOfTestInit` 生成 HoT/CoT，滚动 Nonce 同时保留可配置的过渡历史。
- `BindingUpdate.NonceIndices`、`AlternateCareOfAddress` 和 `Authenticator` 执行 BU 选项校验；`HandleBindingUpdate` 要求 Home 与 Care-of 两条测试记录都存在，拒绝 16 位序列号回退、重放、过期 Nonce 和伪造 CoA。
- `DeriveHomeKeygenToken` / `DeriveCareOfKeygenToken` 支持 SHA-1（RFC 默认）和 SHA-256，均截断为 64 位；`BindingManagementKeyWithAlgorithm` 生成 Kbm，认证选项使用 96 位 HMAC。
- `SetChecksum` / `VerifyChecksum` 按 IPv6 伪首部计算 Mobility Header 校验和。签名后的 BU/BA 校验和可为零或发送时的值，验证时两种形式均兼容。

## 验证

```sh
go test ./...
```

测试覆盖完整 HoTI/CoTI/HoT/CoT/BU/BA 握手、SHA-1 与 SHA-256、Nonce 轮换宽限与过期回放、缺失 Care-of 路径、Alternate CoA 伪造/在途改写拦截，以及 16 位序列号回绕与回退。
