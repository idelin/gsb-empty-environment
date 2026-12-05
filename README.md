流媒体内容安全网关在转码入站 ASF/WMV/WMA 容器文件前，需要拦截利用畸形 GUID 对象长度字段、Header Extension 无限嵌套以及 Simple Index 越界偏移触发播放器堆溢出或资源耗尽的恶意样本。请为该 C++17 媒体安全宿主实现可嵌入的 ASF 容器静态漏洞检测组件。

二进制容器结构：ASF 文件由顶层对象序列组成，每个对象以 16 字节小端 GUID 和 8 字节无符号 `ObjectSize`（含 24 字节对象头本身）起始。重点解析：1）`Header Object`（含 4 字节子对象计数 `NumberOfHeaderObjects` 与 2 字节保留位），其内部嵌套 `File Properties Object`（记录总包数、最小/最大数据包长 `MinDataPacketSize`/`MaxDataPacketSize`）、`Stream Properties Object`（流号 `1..127`、错误纠正与类型特定数据长）、`Header Extension Object`（嵌套子扩展对象流）与 `Content Description / Extended Content Description`；2）`Data Object`（记录固定大小数据包序列）；3）`Simple Index Object`（将时间间隔映射到 `PacketNumber` 与 `PacketCount`）。

安全检测规则与不变量：1）对象尺寸与 64 位溢出防护：任何对象的 `ObjectSize < 24`、`offset + ObjectSize` 发生 64 位整数回绕或超出父容器/文件总边界即刻拒收；`Header Object` 声明的 `NumberOfHeaderObjects` 必须与实际遍历到的合法子对象数量精确一致；2）嵌套深度与对象数量炸弹：`Header Extension Object` 允许再包含扩展子对象，检测并阻断递归深度超限、零长死循环或单文件元数据对象总数超限的构造；3）流号冲突与属性越界：`Stream Properties` 中流号为 0、超过 127 或同一流号重复定义且参数冲突时告警；`TypeSpecificDataLength + ErrorCorrectionDataLength` 加上固定头不得超过该对象 `ObjectSize`；4）数据包几何与索引越界：`File Properties` 中 `MinDataPacketSize == 0`、`MinDataPacketSize > MaxDataPacketSize` 或 `Data Object` 有效区长度与包数不匹配时报错；校验 `Simple Index` 条目的 `PacketNumber + PacketCount` 不得超过实际数据包总数，且拒绝时间索引严重回退或覆盖非法数据偏移的索引表；5）顶层对象区间严格互不重叠。

组件完全基于 C++17 标准库实现，无外部依赖，在 macOS 下干净编译无警告，并附带自包含测试验证合法 ASF 容器、对象尺寸 `<24` 与 64 位回绕、嵌套深度炸弹、流号冲突及索引越界检测。
