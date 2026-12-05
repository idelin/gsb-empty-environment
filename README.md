macOS 软件包准入与供应链安全系统在解包 `.xar` 归档前，需要对原始二进制归档执行解析前静态安全审计，拦截利用 TOC XML 实体膨胀、校验和区重叠、路径穿越与压缩堆膨胀攻击解包引擎的恶意包。为 C++17 供应链安全宿主实现可嵌入的 XAR 静态检测库，仅依赖标准库（TOC 经 zlib 压缩时可由调用方注入解压回调或内建纯标准库限额 inflate 验证）。

格式与布局规范：大端 `xar_header` 至少 28 字节，包含魔数 `0x78617221`（`xar!`）、`size`（头部长度，>= 28）、`version`（1）、`toc_length_compressed`（64 位）、`toc_length_uncompressed`（64 位）与 `cksum_alg`（0=None、1=SHA1、2=MD5、3=SHA256、4=SHA512）。紧随头部的是压缩 TOC 区域，其后为数据堆（Heap），TOC 中所有 `offset` 均相对于 Heap 起始位置（`header.size + toc_length_compressed`）计算。TOC XML 描述 `<checksum>` 偏移/长度、`<signature>` / `<x-signature>` 及嵌套 `<file>` 节点的 `<name>`、`<type>`、`<data>`（含 `offset`、`length`、`size` 与 `encoding`）和 `<link>`。

攻击模型与漏洞检测不变量：攻击者构造恶意 XAR 包常利用以下缺陷：（1）`toc_length_uncompressed` 与 `toc_length_compressed` 膨胀比超限或绝对大小超安全预算（TOC 解压炸弹），或 `header.size + toc_length_compressed` 溢出越界；（2）TOC XML 中包含 `<!DOCTYPE` / `<!ENTITY` 声明（XXE 与 Billion Laughs 实体膨胀攻击）或超深 `<file>` 标签嵌套；（3）`<checksum>` 声明的偏移/长度与 `<file>` 数据区或签名区重叠，或未位于 Heap 合法范围内（CVE 类校验和偏移伪造）；（4）多个 `<file>` 项的 `<data>` 堆区间互相重叠、`offset + length` 溢出或超出文件末尾，或声明的解压后 `size` 与压缩 `length` 构成数据解压炸弹；（5）`<name>` 包含绝对路径、`..` 穿越或空字节，或 `<link>` 软/硬链接目标逃逸归档根目录或构成循环引用。

验收与测试要求：通过自包含单元测试验证标准合法 XAR 归档（含目录、文件、校验和区）零误报放行，并逐类验证 TOC 炸弹、XML 实体注入、校验和与数据区重叠、堆区间越界/重叠、压缩比超限及路径/链接穿越样本均被准确检出并报告具体项与偏移。
