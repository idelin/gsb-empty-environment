Linux 软件包仓库准入网关在接收不可信 `.deb`（Debian 二进制包，底层为 GNU/BSD `ar` 归档）前，需要直接对原始字节流执行归档结构、成员唯一性以及内嵌 `control.tar` / `data.tar` 的路径与权限安全审计，防御攻击者利用重复 `ar` 成员（如两个 `data.tar` 造成验签器与 `dpkg` 解析视图不一致的走私攻击）、成员顺序违例、尾部未声明载荷、`data.tar` 跨路径符号链接逃逸与恶意维护者脚本（`preinst`/`postinst`）隐藏植入。请在当前仓库中实现一个可导入的 Go 包（零外部依赖，仅使用 Go 标准库 `archive/tar`、`compress/gzip`）：

## 实现：`debaudit` 包

位于 `debaudit/`，仅依赖 Go 标准库（`archive/tar`、`compress/gzip`、`crypto/md5`、`regexp` 等），无任何外部模块。

### 快速使用

```go
import "formal.local/w29-24ebbdc903/debaudit"

report, err := debaudit.Audit(file, debaudit.DefaultConfig())
if err != nil {
    // 拒绝该 .deb：err 描述具体违例点
}
// report 含 Package/Version/Architecture、维护者脚本、data 文件清单与 md5 核验结果
```

### 审计流水线

1. **ar 层（`ar.go`）**：校验 `!<arch>\n` 魔数；逐条严格解析 60 字节头部（名称/mtime/uid/gid/八进制 mode/十进制 size/`` `\n `` 结束符）；强制头部偶对齐、奇长成员的唯一填充字节必须为 `\n`；整个流必须被完全消费，拒绝尾部未声明载荷。
2. **Debian 布局铁律（`debaudit.go`）**：恰好三个成员且顺序固定为 `debian-binary`（内容必须 `2.0\n`）、`control.tar[.gz]`、`data.tar[.gz]`；重复角色、白名单外成员、顺序违例一律拒绝，阻断双重 `data.tar` 解析视图不一致走私。
3. **control.tar（`control.go`）**：只允许普通文件与目录，拒绝符号链接/硬链接/设备/FIFO 与路径穿越；`control` 必须为普通文件，RFC 822 字段拒绝重复键，校验 `Package`/`Version`/`Architecture` 与包名字符集；维护者脚本检查可执行位、特权位与禁用外部命令正则；可选解析 `md5sums`。
4. **data.tar 虚拟解包（`data.go`）**：按 tar 顺序构建虚拟 FS，拒绝绝对路径、`..` 穿越、设备/FIFO、重复路径；拒绝绝对或根逃逸符号链接，并拦截经任意符号链接目录的写入（目录符号链接置换）；SUID/SGID 需显式白名单；存在 `md5sums` 时逐文件流式 MD5 比对，拒绝缺失、多余与摘要失配（硬链接按 inode 别名语义交叉核验）。

### 策略配置（`Config`）

- `MaxMemberBytes`：单成员解压上限，缓解解压炸弹。
- `ForbiddenScriptPatterns`：维护者脚本禁用命令正则（`nil` 使用内置默认，含 `curl`/`wget`/`nc -e`/`mkfifo`/`/dev/tcp` 等）。
- `AllowSUIDPaths`：SUID/SGID 虚拟路径白名单，默认全部拒绝。
- `AllowAbsoluteSymlinks`：默认 `false`，绝对/逃逸符号链接直接拒绝。

### 测试

`go test ./...`（24 个用例，含 `-race` 验证）覆盖：合法 `.deb`（无压缩/gzip、含 `md5sums`）全量审计、双 `data.tar` 走私、非法偶对齐填充、control.tar 符号链接、data.tar 绝对/相对符号链接逃逸与目录置换、`..` 与绝对路径穿越、设备/SUID、重复路径、md5 失配/多余/缺失、硬链接交叉核验、尾部载荷与截断归档等。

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
