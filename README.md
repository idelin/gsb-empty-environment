移动应用安全分析平台在离线解析 Android ART 运行时生成的 `.vdex`（Verifier Dependencies & Dex Container）预验证容器前，必须先排查恶意篡改的容器头与节区表，防止下游反编译或字节码提取引擎发生越界读、整数溢出与内存耗尽。为 C++17 移动安全分析宿主实现可嵌入的 VDEX 静态漏洞检测库，仅用标准库，不调用外部工具。

二进制容器规范：小端 VDEX 容器以 4 字节魔数 `vdex` 开头，紧随 4 字节 `vdex_version`（支持 `021` 与 `027` 节区表布局）。在 `021` 布局中，头部声明 `dex_section_version`、`number_of_dex_files`、`verifier_deps_size` 与可选 `DexSectionHeader`（`dex_size`、`dex_shared_data_size`、`quickening_info_size`）；在 `027` 节区表布局中，头部包含 `number_of_sections` 及紧随的 `VdexSectionHeader` 数组（每项含 `section_kind`、`section_offset`、`section_size`，其中 kind 涵盖 `kChecksumSection`、`kDexFileSection`、`kVerifierDepsSection`、`kTypeLookupTableSection`）。DEX 节区内部按顺序排列多个内嵌 DEX 文件及对应的 Quickening 偏移表。

攻击模型与漏洞检测不变量：攻击者可向分析平台投喂畸形 `.vdex` 文件触发解析漏洞：（1）`section_offset + section_size` 发生 32 位无符号加法回绕或超出文件总长度；（2）多个 `VdexSectionHeader` 区间互相重叠，或与头部区域重叠，或同一单值 `section_kind` 重复声明制造解析歧义；（3）`number_of_dex_files` 与 `kChecksumSection` 中 4 字节校验和数组大小不匹配，或内嵌 DEX 的头部 `file_size` 之和超出 `kDexFileSection` 边界、或相邻 DEX 切片偏移重叠；（4）Quickening 信息表偏移指向负值/越界位置，或声明的 `verifier_deps_size` 远超文件实际剩余字节（内存预分配炸弹）。

测试与交付要求：随库提供单元测试，覆盖合法 `021` 与 `027` 两种 VDEX 构造样本（均应判定安全通过），以及针对 32 位偏移回绕、节区重叠、重复 `section_kind`、DEX 切片越界与内存预分配炸弹等畸形样本的检出测试，返回结构化漏洞码与出错偏移。
