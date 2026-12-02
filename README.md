# PCEP 安全核验包

`pcepsec` 是面向广域网 SDN 控制器接入层的 PCEP 安全边界，仅依赖 Go 标准库。它同时覆盖 RFC 5440 基础协议与 RFC 8231 / RFC 8281 有状态 LSP 扩展。

## 核验范围

- 严格校验 PCEP 公共头、对象头、对象长度、保留位、P/I 位和帧边界。
- 对 `P=1` 的未知 Object-Class / Object-Type 返回 `*PCEPError`，不会静默忽略。
- 解析 OPEN 能力、SRP-ID、20 位 PLSP-ID、LSP D 位和 SYMBOLIC-PATH-NAME。
- 按 `(租户, PCC ID, PLSP-ID)` 保存委派表，拒绝未委派、跨会话和跨租户 `PCUpd`。
- 拒绝 `PCUpd` / `PCInitiate` 的 `SRP-ID=0`、`0xFFFFFFFF` 与未闭环重放。
- 解析 ERO/XRO IPv4、IPv6 前缀及 AS 子对象，检测 XRO 排斥与显式 ERO 环路。

## 快速使用

```go
import (
    "net/netip"

    pcepsec "formal.local/w03-b502d0ec66"
)

manager := pcepsec.NewManager()
_ = manager.AddSession("sess-1", "tenant-a", "pcc-a")
_ = manager.SetTenantPolicy("tenant-a", pcepsec.TenantPolicy{
    ExcludedPrefixes: []netip.Prefix{
        netip.MustParsePrefix("10.0.0.0/8"),
    },
    ExcludedASNs: []uint32{64512},
})

message, err := manager.ProcessFrame("sess-1", pcepFrame)
if err != nil {
    if pcepErr, ok := pcepsec.AsPCEPError(err); ok {
        errorType, errorValue := pcepErr.Code()
        _, _ = errorType, errorValue // 填入 PCErr 的 PCEP-ERROR 对象
    }
}
_ = message
```

如果只需要无状态解码，可调用 `pcepsec.DecodeFrame(frame)`；对象级接口包括 `ParseOpenCapabilities`、`ParseSRP`、`ParseLSP`、`ParseERO` 和 `ParseXRO`。路径策略也可独立调用 `pcepsec.ValidatePath(policy, ero, xro)`。

## 测试

```sh
go test ./...
```

测试覆盖正常 `Open -> PCRpt(D=1) -> PCUpd`、未知 P=1 对象拒收、SRP-ID 违规与重放、未委派/跨租户/跨会话 PLSP-ID 劫持，以及 ERO/XRO 前缀与 AS 排斥。
