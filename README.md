内容安全网关与浏览器媒体沙箱预处理模块需要在将不可信 PNG/APNG 图片送入解码器前，对原始字节流执行严格的规范与防攻防审计，拦截攻击者构造的块长度有符号溢出、伪造/错位关键块、超大解压像素炸弹、APNG 帧区域越界覆盖画布以及 `IEND` 之后的尾部 Polyglot 藏毒（如 Acropalypse 截断残留或拼装 ZIP/脚本）。请在当前仓库中实现一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，自行实现 IEEE 802.3 CRC32，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

1. **PNG 签名与块流（Chunk）逐块严格解析**：校验 8 字节文件头 `\x89PNG\r\n\x1a
`，顺序解析每个 Chunk（大端 `uint32 length` 必须 `<= 0x7FFFFFFF`、4 字节 ASCII 字母块类型、数据载荷与大端 `uint32 CRC32`）；对 `type || data` 重算 CRC32 并比对，拒绝任何截断、长度越界或 CRC 失配；强制要求首个块必须为 13 字节 `IHDR`，末块必须为 0 字节 `IEND`，且 `IEND` 之后不得存在任何尾部残留字节（若存在则明确标记 `TRAILING_DATA_AFTER_IEND` 并报告字节偏移与长度）。
2. **`IHDR`/`PLTE`/`tRNS`/`IDAT` 语义顺序与解码炸弹防护**：严格校验 `IHDR` 宽/高非零且 `<= 0x7FFFFFFF`、像素总解码缓冲大小（按位深与通道数计算）不超出可配置安全上限、合法的 `(bit_depth, color_type)` 组合（0/2/3/4/6 各自允许的位深）、`compression=0`/`filter=0`/`interlace∈{0,1}`；校验 `PLTE` 仅在索引色时必选、在灰度图禁止出现、长度必须为 3 的倍数且 `<= 3 * (1 << bit_depth)`、必须位于首个 `IDAT` 之前；校验所有 `IDAT` 块必须连续相邻（拒绝被其他块打断的多义性 `IDAT` 分裂攻击），且禁止重复出现 `IHDR`/`PLTE`/`IEND`。
3. **APNG 动画块（`acTL`/`fcTL`/`fdAT`）序号与画布越界审计**：当存在 `acTL` 时校验其位于首个 `IDAT` 之前且 `num_frames >= 1`；跟踪全部 `fcTL`（26 字节）与 `fdAT` 的 32 位 `sequence_number` 必须从 0 严格连续递增无跳号/重复，校验每个 `fcTL` 的 `(x_offset + width <= IHDR.width)` 与 `(y_offset + height <= IHDR.height)`（防 32 位加法回绕）、`width > 0 && height > 0`、`dispose_op ∈ {0,1,2}`、`blend_op ∈ {0,1}`，并验证实际帧数严格等于 `acTL.num_frames`。

交付头文件、源码、构建配置与单元测试，覆盖合法 PNG 与多帧 APNG、CRC32 篡改、`IEND` 后尾部藏毒、非连续 `IDAT` 分裂、非法 `(bit_depth, color_type)`、APNG `x_offset + width` 32 位回绕越界以及解压像素炸弹阻断等用例。
