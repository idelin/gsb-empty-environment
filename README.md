容器镜像仓库安全准入服务在接收 OCI Image Layout 归档时，需要对原始 `index.json`、Image Manifest、Image Config 与所有文件系统 Tar 层执行离线完整性与解包安全审计，防止攻击者利用 Digest 算法降级、Manifest 与 Config `diff_ids` 失配、OCI Whiteout 文件（`.wh.` / `.wh..wh..opq`）路径穿越或跨层符号链接置换（Symlink Swap）在解包时覆写宿主机敏感文件。请在当前仓库中实现一个可导入的 Go 包（零外部依赖，仅使用 Go 标准库）：

1. **OCI Index / Manifest / Config 严格校验与 Digest 钉扎**：校验 `oci-layout` 版本（`1.0.0`），解析 `index.json`、Image Manifest 与 Image Config JSON（拒绝重复 JSON 键混淆与未知 `mediaType` 伪造）；强制要求全部 Descriptor 的 `digest` 仅使用 `sha256:`（拒绝 `md5:`/`sha1:` 弱算法或未注册算法）且精确匹配对应 Blob 的实际 SHA-256 与声明 `size`；核验 Manifest 中各层顺序对应的未压缩内容摘要与 Image Config `rootfs.diff_ids` 一一严格一致，拒绝多出或缺失层的篡改。
2. **逐层 Tar 虚拟文件系统合并与跨层符号链接逃逸拦截**：按层顺序模拟 OCI 镜像文件系统解包与合并，禁止任何 Tar 条目包含绝对路径逃逸、`..` 父目录穿越、设备节点（`TypeBlock`/`TypeChar`）或硬链接指向不存在/越界目标；重点拦截**跨层符号链接置换攻击**：若 Layer N 创建了指向宿主机目录（如 `/etc` 或 `../../etc`）的符号链接 `app/cfg`，而 Layer N+1 向 `app/cfg/passwd` 写入普通文件或创建硬链接，虚拟解包器必须实时解析路径前缀中的符号链接并直接阻断越界写入。
3. **OCI Whiteout 语义与安全基线审计**：正确实现单文件删除标记 `.wh.<name>` 与目录不透明标记 `.wh..wh..opq` 的层间遮蔽语义，拦截畸形/越界 Whiteout（如 `.wh...`、`.wh..`、含斜杠或指向不存在/越界父目录的 Whiteout，以及非零大小或伪装为符号链接的 Whiteout 文件）；审计最终合并视图中是否存在未授权的 SUID/SGID 文件，并检查 Image Config 中是否设置了禁止的高危配置（如 `User: "0"`/`root` 或未声明非 root 用户策略违例）。

交付 Go 包源码与 `go test` 单元测试，覆盖合法多层 OCI 镜像与合规 `.wh.` 删除合并、Blob Digest/Size 篡改与 `diff_ids` 失配拦截、跨层符号链接置换逃逸阻断、畸形 `.wh...` 与符号链接 Whiteout 拦截以及设备节点/SUID 违例检测等攻防场景。
