宿主机分区与子分区经 Hyper-V VMBus 建立高速通道时，依靠 GPADL（Guest Physical Address Descriptor List）协商共享页并映射为双向无锁环形缓冲区。请基于 C++20 标准库编写可嵌入通道管理层的 GPADL 与环形缓冲隔离库，供虚拟设备驱动调用。

库须解析小端序 `vmbus_channel_gpadl_header`（含 `child_relid`、`gpadl` 句柄、`range_buflen`、`rangecount` 及变长 `gpa_range`）与分片续包 `vmbus_channel_gpadl_body`：每项 `gpa_range` 含 `byte_count`、`byte_offset` 与 64 位客户机物理页帧号（PFN）数组，并将已提交 GPADL 绑定至环形缓冲头部（`write_index`、`read_index`、`interrupt_mask`）与数据页区。

必须执行的隔离约束：
1. 分片重组完整性：校验同句柄首包与续包总长、PFN 总数及 `byte_offset < 4096`；阻断整数溢出、重复句柄、跨 `child_relid` 盗用，以及映射到受保护宿主机 PFN 或与其他分区重叠的页区间。
2. 环形缓冲防双读与越界：子分区可随时篡改共享区索引与包长，读取每条报文时须单次快照索引并校验环绕边界、8 字节对齐与单包长度上限，防 TOCTOU 越界。
3. 生命周期撤防：通道处于 `OPENED` 态时拒绝 `GPADL_TEARDOWN`，仅在通道关闭且页引用归零后回收映射。

请附带可编译的 C++20 接口与实现及自动化测试套件，覆盖多片 GPADL 重组与合法收发，以及 PFN 重叠污染、环绕索引篡改、过早拆链和分片长度溢出拦截。
