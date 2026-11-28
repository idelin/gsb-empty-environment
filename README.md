Linux 软件包仓库准入网关在接收不可信 `.deb`（Debian 二进制包，底层为 GNU/BSD `ar` 归档）前，需要直接对原始字节流执行归档结构、成员唯一性以及内嵌 `control.tar` / `data.tar` 的路径与权限安全审计，防御攻击者利用重复 `ar` 成员（如两个 `data.tar` 造成验签器与 `dpkg` 解析视图不一致的走私攻击）、成员顺序违例、尾部未声明载荷、`data.tar` 跨路径符号链接逃逸与恶意维护者脚本（`preinst`/`postinst`）隐藏植入。请在当前仓库中实现一个可导入的 Go 包（零外部依赖，仅使用 Go 标准库 `archive/tar`、`compress/gzip`）：

1. **Debian `ar` 归档格式（`!<arch>
`）严格解析与防多义性覆盖**：校验 8 字节魔数 `"!<arch>
"`，顺序解析每条 60 字节 ASCII 头部（16 字节文件名、12 字节 mtime、6 字节 uid、6 字节 gid、8 字节 mode、10 字节十进制 size、2 字节结束符 `` `
 ``）及按 2 字节偶对齐填充的成员正文（填充字节必须为 `
`）；严格执行 Debian 二进制包结构铁律：(a) 首成员必须精确为 `debian-binary` 且内容为 `"2.0
"`；(b) 次成员必须为 `control.tar`（支持无压缩或 `.gz`），第三成员必须为 `data.tar`（支持无压缩或 `.gz`）；(c) 严禁出现重复的 `debian-binary` / `control.tar*` / `data.tar*` 成员、严禁出现未白名单授权的额外成员或尾部未消费字节（彻底阻断 `ar` 双重成员走私）。
2. **`control.tar` 元数据完整性与高危维护者脚本审计**：解包 `control.tar`，校验必须包含普通文件 `control`（解析 RFC 822 风格 `Package`/`Version`/`Architecture` 字段，拒绝重复冲突键与非法包名字符），拒绝 `control.tar` 中包含任何符号链接、硬链接、设备节点或路径穿越条目；若包含维护者脚本（`preinst`/`postinst`/`prerm`/`postrm`）按策略记录并检查其文件类型、权限及禁止的外部命令模式。
3. **`data.tar` 虚拟解包路径穿越、符号链接置换与 `md5sums` 交叉核验**：按序模拟解包 `data.tar`，严格拦截：(a) 绝对路径逃逸、`..` 父目录穿越、设备节点（`TypeBlock`/`TypeChar`）及非白名单 SUID/SGID 文件；(b) 目录符号链接置换攻击（先建符号链接指向宿主敏感目录如 `/etc` 再经该链接写入子文件）；(c) 同一路径重复出现导致的覆盖多义性；(d) 当 `control.tar` 包含 `md5sums` 文件时，逐一核验 `data.tar` 中每个普通文件的实际 MD5 与 `md5sums` 清单完全一致（拒绝缺失、多余或摘要失配的篡改文件）。

交付 Go 包源码与 `go test` 单元测试，覆盖合法 `.deb`（含 `md5sums`）全量审计、双 `data.tar` 成员走私拦截、非 `
` 偶对齐填充字节走私、`control.tar` 含符号链接拒绝、`data.tar` 符号链接目录逃逸与 `..` 穿越拦截以及 `md5sums` 篡改失配等攻防场景。
