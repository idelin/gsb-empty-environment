# jp2guard

`jp2guard` 是一个可嵌入医学影像/文档网关的 JPEG 2000 静态安全校验库。它只依赖
C++17 标准库，在把外部传入的 JP2 容器或裸 J2K 码流交给解码器之前，先完成结构、
算术与资源边界检查。

## 能力范围

- 自动识别裸 J2K（首个标记为 SOC）与 JP2 文件。
- 强制校验 JP2 签名盒 `jP  `、`0x0D0A870A` 内容、`ftyp` 合法长度及 `jp2 ` 品牌。
- 递归解析 `jp2h`、`iprp`、`ipco`、`uinf`、`res ` 等已知 Superbox，限制嵌套深度与盒数量。
- 拒绝零/过短 LBox、越界边界、64 位 XLBox 回绕、superbox 子盒越界及相邻区间重叠。
- 检查 SOC、SIZ、COD、COC、QCD、QCC、TLM、SOT、SOD、EOC 的标记段长度与码流边界。
- 检查参考网格、tile 尺寸、分量采样、分片网格的乘法溢出与可配置资源上限。
- 检查分量数、子采样因子、1..38 位分量位深、COD 小波/码块参数和量化子带表长度。
- 验证 SOT 的 tile index、TPsot/TNsot、重复/失序 tile-part、`Psot == 0` 的末分片语义。
- 拒绝 `Psot` 跨出码流尾、覆盖 EOC、缺 SOD、缺 EOC、EOC 后尾随数据等截断载荷。

所有由输入字段驱动的分配和循环均先受固定上限约束；Box 解析栈深度、盒数量、
tile 数量、tile-part 数量、参考网格与分量样本总量均有显式上限。网关可按自身
内存预算收紧 `jp2guard::Limits`。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试使用纯标准库合成单分片、多 Tile、多 Tile-Part 的合规样本，并通过定点变异覆盖
签名、品牌、LBox/XLBox、嵌套深度、SIZ 溢出、位深、COD/QCD/TLM 长度、SOT 顺序、
Psot 越界和 EOC 截断等畸形输入。

## 嵌入示例

```cpp
#include "jp2guard/jp2guard.hpp"

std::vector<std::uint8_t> bytes = read_from_gateway();

jp2guard::ValidationOptions options;
options.limits.maxBoxNestingDepth = 12;
options.limits.maxReferenceGridSamples = 64ULL * 1024ULL * 1024ULL;

auto result = jp2guard::validate(bytes, options);
if (!result.ok()) {
    log_rejection(jp2guard::errorCodeName(result.code), result.offset, result.message);
    return;
}
decode(bytes);
```

`ValidationResult` 同时返回输入格式、Box 数、分量数、参考网格样本数、Tile 数和
Tile-Part 数，便于审计与限流。错误定位使用输入缓冲区内的绝对字节偏移。

命令行工具可用于样本排查：

```sh
jp2guard_cli suspicious.jp2
```

合法输入返回 0；结构拒绝返回 1 并打印错误码与偏移；参数/IO 错误返回 2。
