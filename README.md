Linux 镜像仓库入库审核外部 RPM v4 包时，常面临元数据混淆与签名绕过攻击。RPM v4 由 96 字节 Lead、8 字节对齐 Signature Header、主 Header 与 Payload 组成，每段 Header 含索引区（`nindex * 16`）与存储区（`hsize`）。攻击者会篡改索引 `offset` 越界或破坏自然对齐，在 `HEADERIMMUTABLE`/`HEADERSIGNATURES` 不可变区外追加未签名阴影标签，或在双 Header 注入矛盾的 `PAYLOADSIZE` 制造验签与安装双视图。为该仓库安全网关构建纯 C++17 核验库，供入库流直接嵌入调用。

核心检测要求：
1. **Lead 与双 Header 物理边界**：校验 Lead 魔数 `0xEDABEADB`、`major == 3` 及 Signature Header 16 字节头（魔数 `0x8EADE801`、版本 `0x01`、4 字节保留全零、`nindex`、`hsize`）；计算尾部 8 字节对齐填充定位主 Header，杜绝 `nindex * 16 + hsize` 溢出与截断。
2. **索引对齐、字符串终止与存储区重叠**：遍历两段 Header 条目 `(tag, type, offset, count)`，拒绝重复 Tag、非法类型码（`> 9`）及零计数非空类型；强制 `offset` 自然对齐（INT16/32/64 分别对齐 2/4/8）；核验字符串类条目在 `hsize` 内以 `\0` 终止；构建存储区区间表检出多条目重叠读取同一字节段。
3. **不可变区与双头阴影标签审计**：解析 Tag 62/63 末尾 16 字节区域尾记录，确认 `NAME`/`VERSION`/`RELEASE`/`ARCH`/`DIRNAMES`/`BASENAMES`/`DIRINDEXES`/`FILEMODES` 均落入不可变区，拦截区外未签名阴影标签；交叉比对双 Header 尺寸声明与实际 Payload 长度，并拦截 `DIRNAMES`/`BASENAMES` 拼装出的 `..` 路径穿越。

以自包含 C++17 源码、头文件、CMake 配置与单元测试交付，覆盖合法 RPM v4 包及非对齐 INT64、缺 `\0` 字符串、存储区重叠、阴影标签、双头尺寸冲突和路径穿越用例。
