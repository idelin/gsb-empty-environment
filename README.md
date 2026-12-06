Intel iAPX 432 能力架构强制所有内存访问经由 32 位访问描述符（`AD`）与两级对象表（`OTD -> OT`）寻址，硬件隔离数据段与能力段，并借细化对象（`Refinement`）实施跨信任域最小权限切片。请用纯 C++17 标准库实现可嵌入微内核能力子系统或架构仿真器的 iAPX 432 能力仲裁引擎，供指令访存与对象管理模块调用。

引擎须建模 32 位 `AD`（`Valid`/`Delete`/`Read`/`Write`/`Heap`、3 位 `TypeRights`、12 位 `DirIndex` 与 `ObjIndex`）、两级对象表项（`Storage Descriptor` 含独立数据段/访问段基址与长度、`ObjectType`、生存期层级 `Level`；`Refinement Descriptor` 含父槽位与切片 `[slice_offset, slice_len)`）。

核心能力安全不变量：
1. 数据与能力双段隔离：普通读写仅可命中数据段，严禁伪造或覆写能力段中的 `AD`；能力读写仅限能力段且须 4 字节对齐。
2. `Refinement` 单调缩权与防环：解引用细化对象时校验切片无溢出且落于父边界内，`Read`/`Write`/`Delete`/`TypeRights` 逐级取交集（只缩不增）；检出引用环路或父对象失效即报能力故障。
3. `Amplify` 类型令牌校验：仅持有匹配 `ObjectType` 的有效 `TDO` 令牌时允许受控放大目标 `AD` 权限，阻断跨类型越权。
4. 生存期层级防悬垂：向容器能力段存入 `AD` 时强制校验目标 `Level <= 容器.Level`（禁短寿栈能力写入长寿堆对象），杜绝悬垂引用。

交付 C++17 源码、构建配置与单元测试，验证双段隔离、多级 `Refinement` 缩权与环路检测、`TDO` 放大控制及生存期防悬垂。
