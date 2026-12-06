PowerPC Mac OS 与 BeOS 采用的首选可执行格式（PEF，魔数 `Joy!peff`）在单一容器内耦合容器头、多类节头（代码、未打包数据、模式压缩数据 `pidata` 与加载器节）、导入表、字节码重定位流与导出哈希链；攻击者可借重叠节区、`pidata` 乘法溢出解压炸弹、越界重定位字节码或导出哈希环路诱发加载器堆溢出与死循环。请用纯 C++17 标准库开发可嵌入二进制准入网关的 PEF 静态漏洞检测库，供镜像扫描服务调用。

库按大端序解析 40 字节 `PEFContainerHeader`（`tag1='Joy!'`、`tag2='peff'`、`formatVersion=1`、`sectionCount`、`instSectionCount`）、28 字节 `PEFSectionHeader`（`sectionKind`、`defaultAddress`、`totalSize`/`unpackedSize`/`packedSize`、`containerOffset`）及加载器节内的 `PEFLoaderInfoHeader`、导入表、2 字节重定位字节码（`DDAT`/`CODE`/`DATA`/`DESC`/`SYMR`/`RPT` 等）与导出哈希表。

必须精准检出的攻击面与不变量：
1. 多节物理重叠与尺寸失配：校验 `sectionCount` 无 32/64 位乘加溢出且全节 `[containerOffset, containerOffset + packedSize)` 落于文件内；用区间索引检出任意两节或头区物理重叠，拦截 `packedSize > unpackedSize` 或 `unpackedSize > totalSize`。
2. `pidata` 解压炸弹与越界：完整解码 `Zero`/`Block`/`Repeat`/`RepeatBlock`/`RepeatZero` 及 7 位续传变长整数，防 64 位乘积溢出，拦截输出超 `unpackedSize` 或单指令解压倍率超上限样本。
3. 重定位字节码越界与 `RPT` 死循环：解释每节重定位流，检出写偏移越出节 `totalSize`、非法 `sectionIndex`/`importIndex`、`RPT` 越界回跳或死循环。
4. 导出哈希表越界与缺空终止：校验 `exportHashTablePower` 合法、符号名落于字符串表内且含 `\0` 终止、桶链计数不越界；命中即返回含类别、节号与偏移的结构化拒绝报告。

交付 C++17 源码、构建配置与单元测试，覆盖合法 PEF 放行及节重叠、`pidata` 炸弹、重定位越界与非法 `RPT`、导出表越界拦截。
