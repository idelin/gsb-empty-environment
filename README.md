直播审核与点播上传安全网关在接入 FLV 视频流文件时，需防范攻击者篡改标签间的 `PreviousTagSize` 回溯链制造前后向解析分裂、在 `onMetaData` 脚本标签中植入 AMF0 引用环路（Reference 标记指向祖先对象）或超深嵌套容器耗尽解析栈，以及通过加密过滤位与越界载荷长度诱导解码器越界读。请为该 C++17 审核宿主实现可嵌入的 FLV 与 AMF0 静态漏洞检测引擎。

格式与编码解析：1）FLV 文件头（9 字节起）：魔数 `'F''L''V'`、版本号、类型标志字节（保留位必须为 0，含音频/视频存在位）与 4 字节大端 `DataOffset`（须 `>= 9` 且不得超出文件长）；2）标签序列：紧跟 `PreviousTagSize0`（必须为 0），随后交替出现 FLV Tag 与 4 字节 `PreviousTagSizeN`；每个 Tag 含 11 字节首部（`Filter` 标志位 + 5 位 `TagType`：8=音频、9=视频、18=脚本数据；3 字节大端 `DataSize`；3 字节低位时间戳 + 1 字节高位扩展字节合成的 32 位时间戳；3 字节必须为 0 的 `StreamID`）及 `DataSize` 字节载荷；3）Script Data（`TagType=18`）内部承载的完整 AMF0 类型系统：Number、Boolean、String、Object（`0x03`，以 `0x00 0x00 0x09` 结束）、ECMA Array（`0x08`）、Strict Array（`0x0A`）、Date、LongString、TypedObject 及 Reference（`0x07`，16 位无符号对象表索引）。

恶意特征与安全不变量：1）双向链一致性：`PreviousTagSize0 != 0` 或任意 `PreviousTagSizeN != 11 + DataSize` 时报告回溯长度篡改（防止正向流解析与逆向定位解析看到不同载荷）；2）标志位与越界校验：文件头保留位非零、`StreamID != 0`、`TagType` 非法、或 `offset + 11 + DataSize` 越出文件末尾均须拦截；音频/视频子头（如 AVC `CompositionTime`）长度不足以支撑其声明的封装类型时报告截断越界；3）AMF0 引用环路与嵌套深度炸弹：按规范维护复合对象注册表（仅 Object/ECMA Array/Strict Array/TypedObject 入表），当遇到 `Reference(idx)` 时，不仅校验 `idx` 未越界，还必须检测目标对象是否位于当前活跃解析祖先栈中（自引用/循环引用环路）或累计展开节点数超过安全预算；4）ECMA Array 与 Strict Array 声明计数防膨胀：当数组声明元素个数远超剩余字节所能承载的最小合法元素数时，立即判定为分配炸弹并拒绝预分配。

纯 C++17 标准库构建，无外部依赖，在 macOS 下无告警编译，附带自包含单元测试覆盖合法 FLV+AMF0 流、`PreviousTagSize` 篡改、AMF0 祖先引用环路、深层嵌套截断、Strict Array 计数字节溢出及截断载荷拦截。
