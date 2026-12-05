云主机镜像导入网关在将不受信任的虚拟磁盘挂载到计算节点前，必须对 VMware VMDK 稀疏镜像（HostedSparseExtent）及其描述符元数据执行解析前静态安全审计。为 C++17 镜像准入服务编写可嵌入的静态漏洞检测库，仅使用语言标准库，接收原始二进制镜像缓冲区（或只读随机访问回调）及可选父链镜像表，输出结构化风险报告与明确准入判定。

二进制容器规范：小端 `SparseExtentHeader`（512 字节）以魔数 `0x564D444B`（`KDMV`）开头，包含 `version`、`flags`、`capacity`（扇区数）、`grainSize`（须为 >= 8 且为 2 的幂）、`descriptorOffset`/`descriptorSize`、`numGTEsPerGT`（通常 512）、`rgdOffset`（冗余全局目录）、`gdOffset`（主全局目录）、`overHead`（元数据总扇区数）与 `compressAlgorithm`。全局目录（GD）每项为 32 位扇区号指向全局表（GT），GT 每项为 32 位扇区号指向实际 Grain 数据块（值为 0 或 1 表示稀疏/零块）。

攻击模型与漏洞检测不变量：恶意构造的 VMDK 镜像可通过以下畸形结构触发宿主机虚拟化层越界读、整数溢出、无限递归或磁盘膨胀攻击：（1）`capacity`、`grainSize` 或 `offset * 512` 乘法 64 位溢出，或 `grainSize` 非 2 的幂导致除零与越界；（2）`descriptor`、`GD`、`RGD`、`GT` 与 Grain 数据区间互相重叠，或指向 `overHead` 保留区内的元数据扇区（数据覆盖元数据）；（3）多个 GT 条目别名指向同一物理 Grain 扇区（写时破坏或信息交叉）；（4）主 GD 与冗余 RGD 映射不一致；（5）在多级增量快照描述符中，`CID`/`parentCID` 与 `parentFileNameHint` 构成自引用或循环父链，或链深度超过安全上限，或 `parentFileNameHint` 含路径穿越序列。

验收与测试要求：提供构建脚本与自包含单元测试，分别构造合法稀疏镜像与合法双层父子镜像（须零误报通过），以及覆盖 64 位偏移溢出、元数据与数据区重叠、GT 物理块别名冲突、主备 GD 不一致、父链环路与路径穿越等恶意畸形样本（均须精准检出并标注具体漏洞类型与偏移）。
