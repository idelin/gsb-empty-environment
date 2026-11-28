电子合同与文档安全网关在验签 PDF 1.7/2.0 数字签名时，需要拦截经典的 PDF Shadow Attack（隐藏/替换/隐藏图层阴影攻击）、`ByteRange` 未覆盖全文的尾部走私以及畸形交叉引用表（`xref`）对象号覆盖攻击，确保用户实际看到的内容与签名覆盖的文档修订版本严格一致。请在当前仓库中实现一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

1. **多修订版（Incremental Update）PDF 物理结构与 `xref`/`trailer` 链解析**：解析文件头 `%PDF-1.x`/`%PDF-2.0`（拒绝前置非 PDF Polyglot 偏移走私），定位所有 `startxref` 与 `%%EOF` 标记，自底向上追踪 `/Prev` 链条解析每个修订版的传统 `xref` 表（子段起始对象号、计数、20 字节条目偏移与状态 `n`/`f`）与 `trailer` 字典（`/Size`、`/Root`、`/Prev`）；检测并拒绝 `xref` `/Prev` 循环引用、对象偏移越界、非法对象号重叠或同一修订版内重复定义同一对象号。
2. **签名字典 `/ByteRange` 区间完整性核验**：从签名域对象中提取 `/Type /Sig` 字典的 `/ByteRange [off1 len1 off2 len2]` 与 `/Contents <hex>`，严格校验：(a) `off1 == 0`；(b) `off1 + len1` 精确指向 `/Contents` 十六进制字符串的起始 `<`，`off2` 精确指向对应结束 `>` 之后 1 字节，且中间仅包含合法十六进制字符（拒绝在未签名空洞内塞入额外 PDF 对象或字典键）；(c) `off2 + len2` 必须等于该签名所在修订版的 `%%EOF` 结束位置（拒绝未覆盖整个修订版）；(d) 避免 64 位整数溢出。
3. **签名后增量更新阴影攻击（Shadow Attack）检测**：对比签名覆盖的字节范围 `[0, off2 + len2)` 内的对象快照与文件末尾全部增量更新修订版，逐对象比对修订版之后新增或重定义的对象号与内容：凡在签名后增量更新中重写了 `/Root`（Catalog）、`/Pages` 树、任意已有 `/Page` 对象的 `/Contents` 或 `/Resources`、或引入了新的 `/AcroForm`/`/OpenAction`/`/JavaScript`/`/Launch` 动作，均判定为高危阴影篡改（Shadow Attack）并返回涉事对象号、修订版索引与篡改类型；仅允许符合白名单的合法增量操作（如合规 DSS 长期验证字典或追加独立反签名）。

交付头文件、源码、构建配置与单元测试，覆盖合法单签与合规追加修订版、`ByteRange` 空洞藏匿对象、尾部未签名走私、签名后增量更新替换 `/Page` `/Contents` 的阴影攻击、`xref /Prev` 环路及前置 Polyglot 字节检测等场景。
