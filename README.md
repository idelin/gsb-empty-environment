移动设备安全检测引擎在审计 Android ART 运行时生成的 `.vdex`（Verified DEX）与 `.oat` 容器文件时，需要验证容器头部与内嵌 DEX 校验和列表的一致性，防止被提权恶意组件篡改本地缓存的 `.vdex` 文件（绕过原始 APK 签名校验植入恶意字节码）、构造重叠的节区偏移或伪造 Quickening/Verifier 依赖表触发 ART 加载器越界读写。请在当前仓库中实现一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，自行实现 Adler-32 与 SHA-1，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

1. **VDEX（021/027 现代节区格式）头部与 Section Table 严格解析**：校验 4 字节魔数 `"vdex"`、4 字节版本（`"021\0"` 或 `"027\0"`）、`number_of_sections`；解析全部节区头 `(section_kind, section_offset, section_size)`，严格校验：(a) 节区偏移不覆盖头部与节区表、无 32/64 位回绕且不超出文件长度；(b) 任意两个非空节区的物理区间互不重叠；(c) 不存在重复的 `section_kind`（如重复 `kChecksumSection=0` 或 `kDexFileSection=1` 混淆）。
2. **内嵌 DEX 列表边界遍历与三重完整性核验**：解析 `kChecksumSection` 中的 `uint32_le` 预期校验和数组，与 `kDexFileSection` 中顺序紧邻排列（按 4 字节对齐）的多个原始 DEX 镜像逐一配对；对每个内嵌 DEX 校验 8 字节魔数（`dex
035\0..041\0`）、`file_size` 严格落于 `kDexFileSection` 边界内、重算 `Adler-32(dex[12..file_size))` 与 `SHA-1(dex[32..file_size))` 并分别比对 DEX 自身头部字段，**同时**将每个 DEX 的校验和与外部传入的原始已签名 APK 中 `classes*.dex` 预期校验和/SHA-1 白名单严格比对，捕获任何本地缓存替换（VDEX Poisoning）攻击；确认 `kDexFileSection` 精确耗尽无隐藏未索引间隙。
3. **Verifier Dependencies 节区边界与 OAT 绑定一致性审计**：若存在 `kVerifierDepsSection`（kind 2），校验其头部计数与字符串/类型索引表边界不越界；当同时提供关联 OAT（ELF64 动态库中 `.rodata` 的 `oatdata` 头，魔数 `"oat
"`）时，核验 OAT 头声明的 `dex_file_count`、每个 `OatDexFile` 记录的 `dex_file_location_checksum` 与 VDEX 内嵌 DEX 一一匹配，阻断 OAT 与 VDEX 脱节的降级/替换攻击。

交付头文件、源码、构建配置与单元测试，覆盖合法双 DEX VDEX+OAT 容器验证、节区物理区间重叠、重复 `section_kind`、单字节篡改内嵌 DEX 触发 Adler-32/SHA-1 与 APK 白名单失配、节区尾部隐藏载荷以及 OAT/VDEX 校验和失配等攻防场景。
