Sun/Solaris 与 DTrace 调试链采用的紧凑 C 类型格式（CTF v2/v3）将标签、对象、函数、变长类型表与字符串表紧排于同一容器内；攻击者可构造倒置重叠段、畸形 `vlen` 乘积溢出或恶性递归类型图，诱发内核或解析器越界读与栈耗尽。请用纯 C++17 标准库编写可嵌入镜像准入网关的 CTF v2/v3 静态漏洞检测库，供调试元数据校验模块调用。

库须兼容 v2/v3 布局（解析 `ctf_preamble` 魔数 `0xCFF1`、`version`、`flags` 及 `lbloff`/`objtoff`/`funcoff`/`typeoff`/`stroff`/`strlen`，自动适配大/小端），遍历短/长类型头（`ctf_stype`/`ctf_type`，解码 `ctt_info` 的 `kind` 1–13、`isroot`、`vlen` 及大尺寸结构体 `ctt_lsizehi`/`ctt_lsizelo`）及尾随 `ctf_array`、`ctf_member`/`ctf_lmember`、函数参数与枚举项。

必须精准检出的攻击面与不变量：
1. 段偏移单调与重叠：校验 `lbloff <= objtoff <= funcoff <= typeoff <= stroff` 且 `stroff + strlen` 无 32/64 位回绕并落于容器内，检出段倒置、重叠或未对齐。
2. `vlen` 乘积溢出与截断：按 `kind` 与大尺寸阈值精确计算尾随记录总长，防无符号乘法溢出，检出跨出 `stroff`、未定义 `kind` 或残余字节。
3. 类型图环路与 ID 越界：编号全部类型 ID（`1..N`）并核对所有引用无越界；用有向图三色遍历区分合法指针自引用与高危环路——拦截 `TYPEDEF`/`CONST`/`VOLATILE`/`RESTRICT` 限定环路及 `STRUCT`/`UNION`/`ARRAY` 值包含环路。
4. 字符串表越界与缺空终止：核对所有名称偏移落于 `[0, strlen)` 且表尾前存在 `\0`，命中任一高危项即返回含类型 ID 与偏移的拒绝裁决。

交付 C++17 源码、构建脚本与单元测试，覆盖合法 v2/v3（含合法指针链表）放行及段重叠、`vlen` 溢出、非法环路、ID 越界和缺空终止拦截。
