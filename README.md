邮件附件过滤网关在解包外部 `.7z` 归档时，面临针对元数据解码层的越界读与拒绝服务攻击。7-Zip 头部以 32 字节 `SignatureHeader` 指向尾部 `NextHeader`，内部用专有变长 `UINT64` 编码 `PackInfo`、`UnpackInfo`、`Folder` 编解码管线及 `FilesInfo`。攻击者可篡改 `NextHeaderOffset` 回绕指向头部制造重叠双视图，在 `Folder` 的 `BindPairs` 构造输入/输出流闭环诱发死循环，伪造超高 `UnpackSize/PackSize` 膨胀炸弹，或在 `FilesInfo` 文件名植入 `..` 实现路径穿越。需用纯 C++17 编写一套无外部依赖的静态校验库，嵌入网关解包前链路供调用。

核心校验与阻断范围：
1. **`SignatureHeader` 与 `NextHeader` 边界**：校验 6 字节签名 `37 7A BC AF 27 1C`、版本不高于 `0.4`、后 20 字节 IEEE CRC32（`StartHeaderCRC`）；确认 `32 + NextHeaderOffset + NextHeaderSize` 无 64 位溢出且落于文件内，核对 `NextHeaderCRC`；仅允许首字节 `kHeader(0x01)` 或 `kEncodedHeader(0x17)`，阻断尾随隐藏载荷。
2. **变长 `UINT64`、`PackInfo` 与 `Folder` 绑定图**：按前导 `1` 比特计数解码变长 64 位整数防截断；确认 `PackPos` 与各 `PackSize` 累加不越 `NextHeaderOffset`；解析每个 `Folder` 的 Coder 列表、`BindPairs` 与 `PackedStreams`，构建数据流有向图校验索引不越界、无重复流绑定且无环（`CoderBindCycle`），并按策略阈值拦截压缩膨胀炸弹。
3. **`FilesInfo` 路径审计**：解析 `kName`（UTF-16LE 双字节对齐且双零结尾）、`kEmptyStream` 与 `kAnti`，校验数量匹配 `NumFiles`，拦截绝对路径、盘符、`..` 回溯及重名覆盖。

暴露 `SevenZPolicy`、`SevenZFinding` 与 `inspect_7z` 头文件接口，附带 CMake 构建定义及单元测试，覆盖合法 `.7z` 及 CRC 篡改、`NextHeader` 回绕、`BindPairs` 环路、膨胀炸弹和路径穿越样本。
