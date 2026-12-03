医疗影像归档网关（PACS）接收外部 DICOM（PS3.10）影像时，常遭遇多态载荷夹带与畸形标签流解析攻击。DICOM 以 128 字节导言区和 `DICM` 魔数开头，紧接显式小端 Group `0002` 元头与按 `TransferSyntaxUID` 切换的主数据集。攻击者在导言区植入 PE/ELF 魔数构造 Polyglot、篡改 `0002,0000` 组长吞并后续标签、利用 32 位长 VR（`OB`/`OW`/`OF`/`SQ`/`UC`/`UN`/`UR`/`UT`）与 16 位短 VR 布局差异触发越界读、嵌套数百层未定义长度序列（`VL == 0xFFFFFFFF` 配 `FFFE,E000`）且省略 `FFFE,E0DD` 诱发栈溢出，或篡改封装 `PixelData` 的 Basic Offset Table 越界。需要一套无外部依赖的 C++17 校验库，供影像网关宿主调用。

核心解析与拦截项：
1. **导言区 Polyglot 与 Group `0002` 元头**：扫描前 128 字节是否含 `MZ`、`\x7fELF`、`#!`、`PK\x03\x04` 等可执行魔数；核验偏移 128 处 `DICM`；显式小端解析 `Group 0002`，验证 `0002,0000` 组长与实际字节吻合、Tag 升序无重，并据 `0002,0010` 确定主集端序与显/隐式 VR。
2. **VR 长度边界与 `SQ` 深度炸弹**：显式模式下严格区分长 VR（2 字节零保留 + 4 字节 `VL`）与短 VR（2 字节 `VL`），拦截非法 VR、非 `0xFFFFFFFF` 奇长度及 `offset + VL` 溢出；对未定义长度 `SQ` 与 `FFFE,E000` 追踪嵌套深度与总元素预算，强制所有开启项被 `FFFE,E00D`/`FFFE,E0DD` 正确闭合。
3. **封装 `PixelData (7FE0,0010)` 偏移审计**：解析首个 `FFFE,E000` 内 Basic Offset Table（长度 4 的倍数），确认各偏移精确命中后续帧项起始且不越 `FFFE,E0DD`。

以 `DicomAuditPolicy`、`DicomFinding`、`inspect_dicom` 暴露接口，配套 CMake 配置与纯标准库测试，验证合法显/隐式样本及 Polyglot、组长欺骗、VR 越界、`SQ` 深度炸弹和 `PixelData` 偏移攻击。
