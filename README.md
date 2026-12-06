AIX 64 位扩展通用对象文件格式（XCOFF64）紧密耦合了文件头、可选头、节头表、重定位表、`.loader` 装载器表、带变长辅助槽的符号表及尾随字符串表；攻击者可借畸形 `n_numaux` 辅助计数、伪造重定位索引或重叠节区诱发装载器堆越界、类型混淆或代码段覆写。请用纯 C++17 标准库设计可嵌入二进制准入管线的 XCOFF64 多表漏洞静态检测库，供可执行镜像准入服务调用。

库须按大端序解析 `filehdr`（魔数 `0x01F7`、`f_nscns`、`f_symptr`、`f_nsyms`、`f_opthdr`）、可选 `aouthdr`、72 字节节头 `scnhdr`（`s_vaddr`/`s_size`/`s_scnptr`/`s_relptr`/`s_nreloc`/`s_flags`）、`.loader` 节 `ldhdr`（`l_nsyms`/`l_nreloc`/`l_impoff`/`l_stoff`/`l_symoff`/`l_rldoff`）与 `ldsym`/`ldrel`、18 字节主符号 `syment`（`n_offset`/`n_scnum`/`n_sclass`/`n_numaux`）以及 `f_symptr + f_nsyms * 18` 处的字符串表（首 4 字节为总长）。

必须精准检出的攻击面与不变量：
1. 64 位溢出与物理重叠：对文件头、可选头、节头、非 `BSS` 节、重定位表、符号表与字符串表做无符号 64 位防回绕及文件边界核验，检出区间重叠或表项乘积溢出。
2. 辅助符号越跳与重定位混淆：顺序扫描 `f_nsyms` 记录主符号集合；若 `n_numaux` 越出 `f_nsyms` 上界，或重定位 `r_symndx` 落入辅助符号槽位而非主符号起点、或越界，判高危阻断。
3. `.loader` 交叉越界与字符串走私：校验 `ldhdr` 各子表严格落于 `.loader` 节内且互不重叠，符号与导入字符串偏移在声明长度内且以空字节终止。
4. 虚拟内存 W+X 与节索引越界：检出虚拟地址重叠的可加载节、可写且可执行高危节，以及 `n_scnum` 指向不存在节编号的非法引用。

附带 C++17 源码、构建脚本与单元测试，覆盖合法 XCOFF64 放行，以及 `n_numaux` 越跳、重定位命中辅助槽、`.loader` 重叠、缺空终止和虚址重叠检出。

## 实现说明

库接收完整文件字节，不访问文件系统、不执行镜像内容，所有多字节字段按大端序读取。唯一外部依赖是 C++17 标准库。

### 已解析布局

- `filehdr`：24 字节；读取 `f_magic`、`f_nscns`、`f_symptr`、`f_opthdr`、`f_nsyms`。仅接受魔数 `0x01F7`。
- `aouthdr`：可选，紧跟 24 字节文件头；校验声明长度、文件边界和与后续表的物理重叠。
- `scnhdr`：72 字节；读取节名、`s_vaddr`、`s_size`、`s_scnptr`、`s_relptr`、`s_nreloc`、`s_flags`。
- 普通 `syment`：18 字节；顺序扫描并读取 `n_offset`、`n_scnum`、`n_sclass`、`n_numaux`。
- 普通 XCOFF64 重定位：14 字节；读取 `r_symndx`。
- 主字符串表：起点固定为 `f_symptr + f_nsyms * 18`，首 4 字节为包含该长度字段的总长度。
- `.loader`：`ldhdr` 56 字节，`ldsym` 24 字节且没有 `n_numaux`，`ldrel` 16 字节；读取并交叉校验各表偏移和计数。

### 阻断规则

- 所有区间计算使用无符号 64 位加法/乘法防回绕检查；任何溢出、越界或表项乘积异常都产生高危 finding。
- 文件头、可选头、节头表、非 BSS/TBSS 节原始数据、普通重定位表、主符号表、主字符串表均参与物理区间重叠检测。
- 主符号扫描建立 `Main`/`Aux` 槽位集合；`n_numaux` 越过 `f_nsyms`、`r_symndx` 越界或落到辅助槽位均阻断。
- `.loader` 头、符号表、重定位表、导入字符串表、符号字符串表必须完全落在 `.loader` 声明范围内且两两不重叠。
- 装载器符号名偏移和每个导入字符串必须在声明长度内并能找到 NUL；否则阻断。
- 可加载节按 `s_vaddr + s_size` 做溢出检查和半开区间重叠检测；同时具备文本与数据/BSS/TLS 数据标志的节判定为 W+X 并阻断。
- 正节号必须落在 `1..f_nscns`；XCOFF 保留值 `0`、`-1`、`-2` 允许。非法 `n_scnum` 和装载器节号引用均阻断。

所有 finding 的 `severity` 至少为 `High`，`Report::accepted()` 只有在 finding 列表为空时才返回 `true`，适合准入服务 fail-closed 使用。

## 公共 API

```cpp
#include "xcoff64/analyzer.hpp"

std::vector<std::uint8_t> image = ReadImageBytes();
const auto report = xcoff64::analyze(image);
if (!report.accepted()) {
  for (const auto& finding : report.findings) {
    Log(finding.rule, finding.severity, finding.file_offset,
        finding.section_index, finding.message);
  }
  RejectImage();
}
```

也可直接传入 `const std::uint8_t*` 与字节长度。输入缓冲区在调用期间由调用方持有，库不保留指针。

## 构建与测试

```bash
./build.sh
# 或显式指定构建目录
./build.sh /path/to/build-dir
```

测试使用合成的大端 XCOFF64 镜像，覆盖：

- 合法镜像放行；
- `n_numaux` 越出符号表；
- 普通重定位命中辅助符号槽；
- `.loader` 子表重叠；
- 装载器符号和导入字符串缺失 NUL；
- 可加载节虚址重叠；
- W+X、非法节索引、物理重叠和 64 位区间回绕。
