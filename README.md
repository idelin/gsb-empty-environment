macOS 安装包清单（`.bom`）与资产归档底层采用 Apple `BOMStore` 二进制容器，以块索引表、空闲链表、变量表与嵌入式 B-Tree 组织元数据；攻击者常构造畸形块偏移、别名块索引或环路节点诱发解析器越界读、死循环或类型混淆。请用纯 C++17 标准库编写可嵌入软件供应链安全网关的 `BOMStore` 多表漏洞静态检测库，供归档准入模块调用。

库须按大端序解析 512 字节头部（魔数 `BOMStore`、版本 `1`、`numberOfBlocks`、`indexOffset`/`indexLength`、`varsOffset`/`varsLength`）、块表 `BOMBlockTable`（`address`/`length`）、空闲链表 `BOMFreeList`、变量表 `BOMVars`（名到 `blockIndex`）以及 `BOMTree` 头（`tree`、`blockSize`、`pathIndexes`、`count`）和 `BOMPaths` 节点（`isLeaf`、`count`、`forward`/`backward` 兄弟索引及 `(valueIndex, keyIndex)` 对）。

必须精准检出的攻击面与不变量：
1. 多表区间回绕与重叠：校验头、块表、变量表、已分配数据块与空闲链表无 32/64 位加法回绕且落于文件内；构建有序区间索引检出任意两块重叠或与元数据表/空闲链表重叠。
2. 交叉索引越界与非法别名：核对 `BOMVars` 与 `BOMTree` 引用的 `blockIndex` 处于合法已分配范围且未落入空闲链表；同一数据块被多处非法别名共享、变量重名遮蔽或名称缺空终止均判高危阻断。
3. B-Tree 环路与兄弟链失配：检测父子引用环路、超深度嵌套、同层 `forward`/`backward` 双向指针不对称或成环，以及叶子项总数与 `BOMTree.count` 不符。
4. 结构化裁决：返回精确漏洞类型、块索引/偏移与依据，存在任一高危项即裁决拒绝加载。

附带 C++17 源码、构建配置与单元测试，覆盖合法多级 `BOMTree` 放行，以及块重叠、空闲块悬垂引用、B-Tree 环路、兄弟链伪造和偏移溢出的精准拦截。
