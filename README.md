# pdfsec — PDF 结构与增量更新安全核验库（C++17，零外部依赖）

面向电子合同 / 政务文档验签网关的可嵌入静态库。直接解析原始 PDF 字节流，
在 PKCS#7/CMS 密码学校验（由宿主服务通过回调提供）之前，完成：

- 全部增量修订版本的严格解析与 `/Prev` 链校验；
- 每个签名域 `/V` 字典 `/ByteRange` 的逐字节几何校对与 `/Contents` 十六进制卫生检查；
- 反 PDF Shadow Attack（Hide / Replace / Hide-and-Replace）的增量差异审计；
- USF（Universal Signature Forgery）与 ByteRange 间隙注入、截断、重复键冲突拦截。

编译目标严格使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror`，
本仓库所有目标（库、CLI、测试）在 Apple Clang 21 下零告警通过，
并通过 AddressSanitizer + UndefinedBehaviorSanitizer 全量测试。

## 需求与实现对照

| 任务要求 | 实现位置 | 拦截/校验内容 |
| --- | --- | --- |
| 解析每个 `%%EOF`、`startxref`、传统 `xref`、交叉引用流 `XRef`、`trailer` 的 `/Prev /Size /Root` | `src/pdf_parser.cpp` `parse_revisions` | 行首 `%%EOF` 枚举、startxref 配对、20 字节 xref 条目解析、XRef 流字典与 `/W` 条目解码 |
| `startxref` 越界 | 同上 | `StartxrefOutOfBounds` |
| `/Prev` 链表成环 / 断链 / 目标非法 | 同上 | `PrevChainCycle`、`PrevOffsetOutOfBounds`、`PrevTargetNotXref`、`PrevChainDisconnected` |
| 多个重复 `/ByteRange` 键冲突 | `src/signature_check.cpp` | `DuplicateByteRangeKey`（同时检测重复 `/Contents`） |
| `off1 == 0` | 同上 | `ByteRangeStartNotZero` |
| `off1+len1` 紧贴 `/Contents <` 起始尖括号 | 同上 | `ByteRangeGapBeforeContents`（间隙注入/重叠） |
| `off2` 紧贴 `>` 闭合尖括号之后 | 同上 | `ByteRangeGapAfterContents` |
| `off2+len2` 精确覆盖**该签名所属修订版** `%%EOF` 末尾 | 同上 | `ByteRangeEndDoesNotReachEof`（截断）/ `ByteRangeEndBeyondRevision`（越入后续修订） |
| `/Contents` 十六进制串夹带未覆盖非空白字符 | 同上 | `ContentsHexIllegalChar`、`ContentsHexOddLength`、`ContentsEmpty` |
| 签名修订快照 vs 后续全部增量对象集合的差异审计 | `src/shadow_audit.cpp` | 受保护图（Root/Pages/Page/Contents/Resources/Font/XObject/AcroForm/Fields/Annots）分类比对 |
| 白名单：新增独立签名域、DSS、时间戳 | 同上 | 仅放行“新的、ByteRange 自洽且几何合法的后续签名/时间戳对象闭包”与“最终 Catalog `/DSS` 子树”；Page `/Annots` 与 AcroForm `/Fields` 仅允许**追加**合法签名域 |
| 拦截覆写 `/Root`、`/Pages`、页面 `/Contents`、字体/表单 `/XObject`、`/AcroForm` 字段值（合同金额）、`/Annots` 隐藏层 | 同上 | `ShadowRootChanged` / `ShadowRootUnexpectedKey` / `ShadowPagesOverwritten` / `ShadowPageContentsOverwritten` / `ShadowXObjectOverwritten` / `ShadowFontOverwritten` / `ShadowFieldOverwritten` / `ShadowAnnotOverwritten` / `ShadowAnnotIllegalAddition` / `ShadowUnexpectedObjectAddition|Modification` 等 |
| 单元测试：合规单签/双签放行、BR 非 0 起点与间隙注入拦截、覆写 `/Pages` 与页面 `/Contents` 的 Shadow 拦截、`/Prev` 环路拒绝 | `tests/`（31 个用例） | 全部通过 `ctest` |

## 目录结构

```
include/pdfsec/pdfsec.hpp     唯一公开 API（Report / Options / CryptoCallback）
src/pdfsec_internal.hpp       内部模型与解析器声明
src/pdf_parser.cpp            词法/值解析、修订与 xref 链、原始对象扫描
src/signature_check.cpp       签名枚举、ByteRange 几何与 Contents 校验、回调编排
src/shadow_audit.cpp          反 Shadow Attack 增量差异审计与白名单
src/pdf_verifier.cpp         公开 API、文件读取、判定汇总与码表
tests/test_framework.hpp      零依赖微型测试框架
tests/pdf_fixture.hpp/.cpp   字节精确 PDF 构造器 + 全部攻击变体生成器
tests/test_revisions.cpp      修订链 / 单签 / 双签 / DSS / XRef 流 / 时间戳 / 环路
tests/test_byte_range.cpp     ByteRange 与 Contents 各类篡改
tests/test_shadow.cpp         Shadow Attack 各目标与白名单对照
tests/test_api.cpp            文件往返与报告摘要
tools/pdfsec_cli.cpp          命令行核验工具
tools/make_fixtures.cpp       生成合规/攻击 PDF 测试向量到目录
scripts/build_and_test.sh     一键配置 + 严格编译 + ctest
CMakeLists.txt                构建 pdfsec 静态库、CLI、向量工具、测试
```

## 构建与测试

要求 C++17 编译器（已验证 Apple Clang 21 / clang 系列）与 CMake ≥ 3.16。

```bash
# 一键（推荐，脚本会处理 macOS 下 /usr/bin/ar 的 xcode 垫片问题）
./scripts/build_and_test.sh

# 或手动
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库目标 `pdfsec`（静态库，`POSITION_INDEPENDENT_CODE`）以
`-Wall -Wextra -Wconversion -Werror` 编译；`CMAKE_CXX_EXTENSIONS=OFF`
确保实际命令行为 `-std=c++17`（可在 `build/CMakeFiles/pdfsec.dir/flags.make`
中核对）。嵌入方直接链接 `libpdfsec.a` 并包含 `include/` 即可，无第三方依赖。

> macOS 提示：若 `/usr/bin/ar` 是失效的 xcode-select 垫片（报
> “No developer tools were found”），CMakeLists 会自动选用
> `/Library/Developer/CommandLineTools/usr/bin/ar`；也可在构建前
> `export PATH="/Library/Developer/CommandLineTools/usr/bin:$PATH"`。

## 命令行工具

```bash
./build/pdfsec_cli verify path/to/contract.pdf            # 结构核验，PASS 退出 0 / REJECT 退出 1
./build/pdfsec_cli verify contract.pdf --require-crypto   # 无回调时按失败处理（CLI 不内置密码学）

# 生成全部合规与攻击向量（默认写入 pdfsec-fixtures/）
./build/pdfsec_make_fixtures "$TMPDIR/pdfsec-fixtures"
for f in "$TMPDIR/pdfsec-fixtures"/*.pdf; do ./build/pdfsec_cli verify "$f"; done
```

生成的向量包括：`single.pdf`、`double.pdf`、`double_dss.pdf`、
`timestamp.pdf`、`xref_stream.pdf`、`duplicate_byte_range.pdf`，
以及 13 个攻击向量（BR 非零起点 / 间隙 / 截断 / 越界 / Contents 夹带 /
重复键 / Prev 环 / startxref 越界 / Shadow 的 Pages、Root、Contents、
XObject、金额字段、隐藏注释）。

## 嵌入 API 与 PKCS#7 回调

```cpp
#include "pdfsec/pdfsec.hpp"

pdfsec::Options options;
options.crypto = [](const pdfsec::CryptoInput& in, std::string& err) -> bool {
    // in.bytes/in.size 为原始 PDF；两段待签名数据为
    //   [in.segment1_offset, +in.segment1_length)
    //   [in.segment2_offset, +in.segment2_length)
    // in.contents 为 /Contents 十六进制解码后的 PKCS#7/CMS（Detached）。
    // 在此调用网关既有的 PKCS#7 验签 + 证书链/吊销策略，返回是否通过。
    return my_pkcs7_verify(in.bytes, in.size,
                           in.segment1_offset, in.segment1_length,
                           in.segment2_offset, in.segment2_length,
                           in.contents, err);
};

pdfsec::Report report = pdfsec::verify_pdf(bytes.data(), bytes.size(), options);
if (!report.ok()) {
    for (const auto& f : report.findings) {
        // f.code / f.severity / f.message / f.object_number / f.revision / f.offset
        log_warn("%s obj=%d rev=%d: %s",
                 pdfsec::finding_code_name(f.code),
                 f.object_number, f.revision, f.message.c_str());
    }
    reject();
}
// report.signatures 给出每个签名的几何锚点与回调结果；
// 网关可据此做签名者身份、时间戳、DSS 等进一步策略判定。
```

`verify_pdf_file(path, options)` 为读文件便捷封装。未提供回调时库执行纯结构
核验（`Report::structure_ok`）；设置 `Options::crypto_required=true` 后，
缺少回调即判定失败。回调抛异常会被捕获并记为 `CryptoCallbackFailed`。

## 关键安全规则语义

1. **修订版本锚定**：第 `i` 个 `%%EOF`（0 基）界定修订段 `S_i`；签名字典
   物理位于 `S_i` 时，其 ByteRange 第二段必须恰好结束于该 `%%EOF` 之后
   （`eof[i].end`）。因此双签中第一个签名锚定第一次签名修订的 EOF，
   第二个签名覆盖到最终 EOF——后续追加修订天然落在第一个签名的 ByteRange
   之外，必须由 Shadow 审计证明其仅为白名单追加。
2. **ByteRange 四等式**：`b0 == 0`；`b0+b1 == <` 偏移；`b2 == >` 偏移 + 1；
   `b2+b3 == 所属修订 EOF 末尾`。任一不等即拒绝，消除包裹间隙、截断与
   跨修订越界。`/Contents` 十六进制体只允许 hex 数字与 PDF 空白。
3. **Shadow 差异审计**：对每个签名修订 `k`，构建 `k` 时刻从 `/Root` 可达的
   受保护对象图与角色集合（Pages 树、Page、Contents 流、资源中的
   Font/XObject 及其 Form 递归资源、AcroForm 字段树、Annots）。对 `k` 之后
   每个修订中物理重写/新增的对象分类处置：
   - Catalog 仅允许保持全部既有键值不变并新增 `/DSS`；
   - Page 仅允许除 `/Annots` 外全部冻结，`/Annots` 只能在尾部追加
     “全新的、自身 ByteRange 几何合法且属于更晚修订”的签名域 Widget；
   - AcroForm 仅允许 `/Fields` 同样的尾部追加合法签名域；
   - 其余受保护对象（页面内容流、Pages 节点、字体、XObject、既有字段/注释/
     签名字典）任何重写均拒绝；
   - 新增对象必须属于“后续合法签名/时间戳闭包”或“DSS 子树”，
     或为 `/Type /XRef` 修订元数据，否则按未授权对象注入拒绝。

## 测试覆盖（31 个用例）

- 合规单签（带/不带回调、`crypto_required`、回调失败）、双签、双签+DSS、
  XRef 流修订、文档时间戳白名单、文件往返与报告码表；
- ByteRange 非 0 起点、Contents 前间隙、Contents 后间隙、尾部截断、
  越入后续修订、Contents 夹带 `Z`、重复 `/ByteRange`、双签几何独立复核；
- `/Prev` 环、`startxref` 越界、缺失 `%%EOF`、非 PDF、不存在文件；
- Shadow：覆写 `/Pages`、覆写 `/Root`、覆写页面 `/Contents`、覆写
  Form `/XObject`、篡改 AcroForm 金额字段、新增白色遮盖注释层、
  双签之后再追加 Shadow 修订，以及合法双签白名单对照。

## 已知边界

- 库不实现 Flate/ObjStm 解压（零外部依赖约束）：XRef 流字典的
  `/Prev /Size /Root` 等明文字段与未压缩 `/W` 条目完整解析；
  内容审计基于原始字节中的对象定义扫描，覆盖未压缩的常规 PDF 1.7/2.0
  增量签名场景。PKCS#7 密码学校验完全由回调负责。
- 库做结构与增量语义安全判定；签名者证书链、吊销、可信时间戳策略由
  宿主验签服务在回调及后续流程中完成。
