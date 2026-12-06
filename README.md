AIX 64 位扩展通用对象文件格式（XCOFF64）紧密耦合了文件头、可选头、节头表、重定位表、`.loader` 装载器表、带变长辅助槽的符号表及尾随字符串表；攻击者可借畸形 `n_numaux` 辅助计数、伪造重定位索引或重叠节区诱发装载器堆越界、类型混淆或代码段覆写。请用纯 C++17 标准库设计可嵌入二进制准入管线的 XCOFF64 多表漏洞静态检测库，供可执行镜像准入服务调用。

库须按大端序解析 `filehdr`（魔数 `0x01F7`、`f_nscns`、`f_symptr`、`f_nsyms`、`f_opthdr`）、可选 `aouthdr`、72 字节节头 `scnhdr`（`s_vaddr`/`s_size`/`s_scnptr`/`s_relptr`/`s_nreloc`/`s_flags`）、`.loader` 节 `ldhdr`（`l_nsyms`/`l_nreloc`/`l_impoff`/`l_stoff`/`l_symoff`/`l_rldoff`）与 `ldsym`/`ldrel`、18 字节主符号 `syment`（`n_offset`/`n_scnum`/`n_sclass`/`n_numaux`）以及 `f_symptr + f_nsyms * 18` 处的字符串表（首 4 字节为总长）。

必须精准检出的攻击面与不变量：
1. 64 位溢出与物理重叠：对文件头、可选头、节头、非 `BSS` 节、重定位表、符号表与字符串表做无符号 64 位防回绕及文件边界核验，检出区间重叠或表项乘积溢出。
2. 辅助符号越跳与重定位混淆：顺序扫描 `f_nsyms` 记录主符号集合；若 `n_numaux` 越出 `f_nsyms` 上界，或重定位 `r_symndx` 落入辅助符号槽位而非主符号起点、或越界，判高危阻断。
3. `.loader` 交叉越界与字符串走私：校验 `ldhdr` 各子表严格落于 `.loader` 节内且互不重叠，符号与导入字符串偏移在声明长度内且以空字节终止。
4. 虚拟内存 W+X 与节索引越界：检出虚拟地址重叠的可加载节、可写且可执行高危节，以及 `n_scnum` 指向不存在节编号的非法引用。

附带 C++17 源码、构建脚本与单元测试，覆盖合法 XCOFF64 放行，以及 `n_numaux` 越跳、重定位命中辅助槽、`.loader` 重叠、缺空终止和虚址重叠检出。
