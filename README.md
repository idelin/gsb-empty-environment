嵌入式固件安全准入管线在将外部设备树二进制镜像（Flattened Device Tree，FDT）合入引导配置前，必须对原始字节流执行静态漏洞审计，拦截可导致引导加载程序（Bootloader）或内核解析器发生栈溢出、越界字符串读取与物理内存映射冲突的恶意镜像。请为 C++17 固件审查宿主编写可嵌入的 FDT 静态漏洞检测库，零外部依赖。

二进制格式规范：遵循 Devicetree Specification 大端编码。40 字节 `fdt_header` 以魔数 `0xD00DFEED` 开头，包含 `totalsize`、`off_dt_struct`、`off_dt_strings`、`off_mem_rsvmap`、`version`（>= 16）、`last_comp_version`、`boot_cpuid_phys`、`size_dt_strings` 与 `size_dt_struct`。内存保留区（`mem_rsvmap`）为若干 16 字节 `(address, size)` 64 位大端条目并以 `(0, 0)` 终止。结构块（`dt_struct`）由 4 字节对齐令牌流构成：`FDT_BEGIN_NODE`（`0x1`，后接以 NUL 结尾的节点名并按 4 字节填充）、`FDT_END_NODE`（`0x2`）、`FDT_PROP`（`0x3`，后接 `len`、`nameoff` 与对齐载荷）、`FDT_NOP`（`0x4`）及唯一终止符 `FDT_END`（`0x9`）。

攻击模型与检测不变量：恶意 FDT 镜像可通过以下方式攻击固件解析器：（1）`totalsize` 与实际缓冲区长度不符，或 `dt_struct`、`dt_strings`、`mem_rsvmap` 与 40 字节头部两两区间重叠、未满足 4/8 字节对齐要求或发生 32 位偏移加长度溢出；（2）`mem_rsvmap` 缺少 `(0, 0)` 终止项、条目 `address + size` 64 位回绕，或存在相互重叠的物理保留区间；（3）结构块中连续嵌套海量 `FDT_BEGIN_NODE` 超过安全深度上限（栈溢出炸弹），或 `FDT_BEGIN_NODE` 与 `FDT_END_NODE` 不配对、`FDT_END` 缺失或提前结束，或根节点外存在孤立属性；（4）`FDT_PROP` 的 `nameoff` 超出 `size_dt_strings` 或对应字符串在字符串块末尾前未出现 NUL 终止符（越界字符串读），或同节点下出现重复属性名与非法节点名字符。

验证要求：提供自包含单元测试，验证合法多层级 FDT 二进制镜像（含保留内存区、嵌套节点与属性）零误报通过，并覆盖区块重叠、内存保留区回绕与重叠、深度嵌套炸弹、未闭合节点、无 NUL 终止字符串越界等恶意样本的精确检出。
