# ociaudit

OCI Image Layout 离线完整性与解包安全审计包，零外部依赖（仅 Go 标准库）。

## 使用方式

```go
import "formal.local/w29-c678e0bb10/ociaudit"

report, err := ociaudit.Audit("/path/to/oci-layout-root")
if err != nil {
    var v *ociaudit.Violation
    if errors.As(err, &v) {
        // v.Code 为稳定的违例类别，见 ViolationCode 常量
        log.Fatalf("audit blocked: %s (%s)", v.Code, v.Detail)
    }
    log.Fatal(err)
}

// 完整性/解包安全全部通过后，检查基线类发现：
for _, finding := range report.Findings {
    fmt.Printf("baseline: %s %s %s\n", finding.Code, finding.Subject, finding.Detail)
}
```

## 审计能力

- **Digest 钉扎**：仅接受 `sha256:` 算法，blob 实际 SHA-256 与声明 `size`
  必须与 Descriptor 精确匹配；`md5:`/`sha1:` 等弱算法与未注册算法直接拒绝。
- **严格 JSON**：`index.json`、Manifest、Config 解析拒绝重复键；index 与
  manifest 额外拒绝未知字段；`mediaType` 必须位于 OCI 白名单。
- **diff_ids 核对**：逐层计算未压缩 tar 的 SHA-256，与 Config
  `rootfs.diff_ids` 按层顺序逐一比对，层数不一致直接拒绝。
- **虚拟解包安全**：拒绝绝对路径、`..` 穿越、块/字符设备节点、悬空或
  越界硬链接；写入前实时解析父路径符号链接，阻断跨层 Symlink Swap。
- **Whiteout 语义**：实现 `.wh.<name>` 删除与 `.wh..wh..opq` 目录遮蔽，
  拦截畸形/越界/非零大小/符号链接伪装的 whiteout。
- **安全基线**：最终合并视图扫描 SUID/SGID 文件；Config `User` 为空、
  `0`、`root` 等 root 身份记录为基线违例。

## 错误分类

阻断式错误均为 `*Violation`，其 `Code` 取值见 `ViolationCode` 常量
（如 `ViolationSymlinkEscape`、`ViolationDigestMismatch`、
`ViolationMalformedWhiteout`）。SUID/SGID 与 root 用户属于策略基线，
通过 `AuditReport.Findings` 返回而非硬错误。

## 测试

```sh
go test -race -count=1 ./...
go test -cover ./...
```

测试覆盖合法多层镜像与合规 whiteout 合并、Blob Digest/Size 篡改、
diff_ids 失配、跨层符号链接置换（绝对/相对/硬链接/循环）、畸形 whiteout、
设备节点与 SUID/SGID、root 用户策略等攻防场景。
