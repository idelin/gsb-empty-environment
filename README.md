# amf3_secure — C++17 AMF3 安全防护解析库

面向流媒体 / 消息中间件报文接入层的可嵌入 AMF3（Action Message Format 3）
解码前端。仅依赖 C++17 标准库，无第三方依赖；对不可信网络端点发来的二进制
AMF3 对象做严格边界、引用环、嵌套深度与复合放大防护，默认拒绝
`Externalizable` 对象。

## 为什么有两套标记表

AMF3 在工业界存在两套并存的标记编号约定，本库都支持，并以任务契约描述的
“`0x00` Undefined 至 `0x11` Dictionary”那一套为**默认方言**
（`amf3::Dialect::Streaming`，与 librtmp/RTMPDump、Wowza、Zend_Amf、
goamf、Monibuca 及 Cisco Talos AMF3 通告中的流生态约定一致）：

| 字节 | Streaming（默认，任务契约） | AdobeClassic（PyAMF/Flex/Wireshark） |
| --- | --- | --- |
| `0x00` | Undefined | Undefined |
| `0x01` | Null | Null |
| `0x02` | Boolean **false**（独立标记，无载荷） | Boolean 标记 + 1 字节值 |
| `0x03` | Boolean **true**（独立标记） | Integer（U29） |
| `0x04` | Integer（U29，S29 符号扩展） | Double（8 字节 BE） |
| `0x05` | Double | String（UTF-8-vr） |
| `0x06` | String | XMLDocument |
| `0x07` | XMLDocument | Date |
| `0x08` | Date | Array |
| `0x09` | Array | Object |
| `0x0A` | Object | XML |
| `0x0B` | XML | ByteArray |
| `0x0C` | ByteArray | VectorInt |
| `0x0D` | VectorInt | VectorUInt |
| `0x0E` | VectorUInt | VectorDouble |
| `0x0F` | VectorDouble | VectorObject |
| `0x10` | VectorObject | Dictionary |
| `0x11` | **Dictionary** | （未使用 → UnknownMarker） |

Streaming 方言的 Object 头 U29 采用三段式打包（对应规范的
`U29O-ref` / `U29O-traits-ref` / inline traits）：

- `bit0 == 0`：对象引用，索引 = `header >> 1`（对象引用表）；
- `bit0 == 1, bit1 == 0`：Traits 引用，索引 = `header >> 2`（Traits 表），
  随后按被引用 traits 读取成员值；
- `bit0..1 == 11`：内联 traits：`bit2`=externalizable、`bit3`=dynamic、
  密封成员数 = `header >> 4`，后跟类名与成员名（均走字符串引用表）。

AdobeClassic 方言使用紧凑单比特打包：`bit0==0` 为对象引用；否则内联 traits，
`bit1`=externalizable、`bit2`=dynamic、成员数 = `header >> 3`。

`Dialect::Auto` 会先用 Streaming 完整解析，失败再用 AdobeClassic 重试；
两次尝试执行完全相同的安全预算。接入层若确定对端是标准 Flash/PyAMF 流量，
可显式传 `Dialect::AdobeClassic`。

## 目录结构

```
include/amf3/
  amf3.hpp      伞头文件，一次性包含全部公共 API
  dialect.hpp   Dialect 枚举与 Object 头打包规则
  error.hpp     ErrorCode / ErrorInfo / Amf3Error
  u29.hpp       1–4 字节 U29 解码、S29 符号扩展、最短编码
  utf8.hpp      严格 UTF-8 校验
  value.hpp     Value 类型模型（共享子树的 DAG）
  markers.hpp   两套方言的标记映射
  options.hpp   ParseOptions 预算、Externalizable 钩子、ParseOutcome
  parser.hpp    parse / parseSafe 入口
  writer.hpp    ByteWriter 与带三表的 Encoder（测试夹具/往返）
src/            error.cpp value.cpp parser.cpp writer.cpp
tests/          自研零依赖测试框架 + 40 个对抗/合法/往返用例
tools/amf3_decode.cpp   命令行解码前端（文件或 --hex）
examples/amf3_usage.cpp 接入层嵌入示例
CMakeLists.txt  静态库 amf3_secure、CLI、示例、CTest
```

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++17 的编译器（AppleClang / GCC / Clang 均可），
无第三方依赖、无需联网。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure      # 40 个单元用例；CTest 共 10 项（套件 + 9 个 CLI 端到端）
./build/amf3_tests                              # 直接运行详细测试输出
./build/amf3_decode --hex 0903010900            # 攻击样例：自引用环 -> 退出码 2
./build/amf3_decode path/to/message.amf3 --dialect streaming --hostile
./build/amf3_usage 0905010a1301037604050a010409
```

macOS 上若 `/usr/bin/ar` 是失效的 xcode-select shim，CMake 会在检测到
`/Library/Developer/CommandLineTools/usr/bin/ar` 时自动改用真实归档工具；
也可手动 `-DCMAKE_AR=.../ar -DCMAKE_RANLIB=.../ranlib`。

消毒验证（已在本环境执行通过）：

```bash
cmake -S . -B build-san \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -g -O1" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-san -j && ./build-san/amf3_tests
```

## 快速使用

```cpp
#include "amf3/amf3.hpp"

amf3::ParseOptions options = amf3::ParseOptions::hostile(); // 接入层严预算
options.dialect = amf3::Dialect::Streaming;                // 任务契约方言

// 抛异常风格
try {
    amf3::Value root = amf3::parse(data, size, options);
    std::cout << amf3::dumpValue(root);
} catch (const amf3::Amf3Error& e) {
    // e.code() 为稳定错误码，e.offset() 为出错字节偏移，e.what() 为诊断文本
    logReject(e.code(), e.offset(), e.what());
}

// 无异常风格（适合禁用异常的接入层）
amf3::ParseOutcome outcome = amf3::parseSafe(data, size, options);
if (!outcome.ok) { handle(outcome.error.code, outcome.error.offset); }
```

`Value` 以 `Type` 标签加字段表达全部 AMF3 类型；复合子节点通过
`std::shared_ptr<Value>` 共享，合规的引用复用生成共享 DAG（解析器保证
不存在环）。需要独立副本可用 `amf3::cloneTree`，结构比较用 `amf3::deepEquals`。

注册受信任的 Externalizable 解码器（默认无处理器即拒绝）：

```cpp
options.externalizableHandler =
    [](amf3::ExternalizableReader& reader,
       const amf3::ExternalizableContext& ctx) -> std::shared_ptr<amf3::Value> {
        auto node = std::make_shared<amf3::Value>();
        node->type = amf3::Type::Array;
        const uint32_t n = reader.readU29();   // 边界检查由 reader 保证
        for (uint32_t i = 0; i < n; ++i) {
            /* reader.readAmf3Value() 可嵌套解码 AMF3 值 */
        }
        return node;
    };
```

## 安全防护与需求覆盖

| 攻防要求 | 实现位置 | 对抗测试 |
| --- | --- | --- |
| U29 1–4 字节规则、续位截断阻断、29 位符号扩展 | `include/amf3/u29.hpp`、`src/parser.cpp` 的 `Cursor::readU29`/`signExtendS29` | `U29_Direct_Wire_Rules`、`U29_Sign_Extension_Is_29_Bit`、`Streaming_Integer_Marker_And_Truncation` |
| String/ByteArray/Vector 长度越界与乘法溢出 | `readStringVr`/`readByteArray`/`readVector`、`checkedMultiply`，先比对剩余字节再分配 | `Attack_U29_Truncation_*`、`Attack_Declared_Count_Outruns_Input`、`Attack_Forged_Huge_Vector_*` |
| 字符串 / 对象 / Traits 三表引用越界 | 三张独立表加索引上界检查 | `Attack_String_Table_*`、`Attack_Object_Table_*`、`Attack_Traits_Table_*` |
| 自引用 / 祖先环（严格非环） | 引用条目 `Building/Complete` 状态；构造中条目被引用即 `CyclicReference`；完成节点以共享 DAG 放行复用 | `Attack_Self_Reference_Cycle_Array`、`Attack_Ancestor_Object_Cycle_*`；合法复用见 `Legal_All_Types_*`、`Legal_Object_Traits_Table_Reuse` |
| Traits 成员数超预算 | 解码头后立即比对 `maxTraitMembers` | `Attack_Traits_Member_Count_Over_Budget` |
| 嵌套深度 / 总节点数 / 容器成员放大 | 递归深度守卫、节点计数、每容器成员预算；默认 `maxDepth=128`、`maxNodes=2e6`、`maxContainerMembers=1e6` | `Attack_Nested_Container_Bomb_Depth_Cap`、`Attack_Total_Node_Budget_Amplification`、`Security_Large_Distinct_Dictionary_*` |
| 重复键 / NUL 键名走私 | 对象/数组键哈希去重、Dictionary 规范字节哈希去重、键/类名/trait 名拒绝 NUL；严格 UTF-8 校验 | `Attack_Duplicate_*`、`Attack_Nul_Byte_Key_*`、`Attack_Invalid_Utf8_*` |
| Externalizable 默认拒绝 | 无 `externalizableHandler` 即 `ExternalizableDenied` | `Attack_Externalizable_Default_Deny_And_Hostile`、`Legal_Externalizable_Registered_Decoder_Runs` |
| 随机畸形输入不崩溃 | 4000 组确定性变异 × 双配置解析 + ASan/UBSan | `Security_Random_Mutation_Fuzz_Never_Escapes` |
| 合法复杂报文与合规引用放行 | 全类型手工夹具 + 编码器往返 + 双方言 | 8 个 `Legal_*` 用例、2 个 `RoundTrip_*` 用例及编码器/hex/dump 用例 |

规定的五个必拦攻击均有单元断言与 CTest/CLI 双重验证：
`U29` 截断（`04 80`）、引用越界（`06 00` / `0a 01`）、自引用环
（`09 03 01 09 00`）、伪造超大 Vector（`0f ff ff ff ff 00`）、
嵌套炸弹（130 层 Array 链）。

## 错误码

`amf3::ErrorCode`：`EmptyInput`、`TruncatedInput`、`UnknownMarker`、
`InvalidBoolean`、`InvalidUtf8`、`LengthOutOfBounds`、`LimitExceeded`、
`ReferenceOutOfRange`、`CyclicReference`、`TraitCountExceeded`、
`DuplicateKey`、`UnsafeKey`、`ExternalizableDenied`、`InvalidFlag`、
`TrailingBytes`、`CallbackError`、`InternalError`。所有拒绝都带字节偏移。

## 集成

`target_link_libraries(your_frontend PRIVATE amf3_secure)` 并把
`include/` 加入包含路径即可；库为静态库，公共头仅依赖 C++17 标准库。
也可 `cmake --install build` 安装头文件与 `libamf3_secure.a`。

## 约定与边界

- 一次 `parse` 解码**一个** AMF3 值；默认要求输入全部消费（`TrailingBytes`），
  可通过 `ParseOptions::requireFullConsumption=false` 关闭。
- 长度/计数全部来自 U29，且先做预算与剩余字节检查；分配规模受策略上限约束，
  不会按未校验的声明长度直接扩容。
- 解析图严格无环：引用只指向已完成构造的表项，输出为共享子树 DAG。
- 本库是格式解码与安全防护组件，不实现 AMF0/RTMP 分块/握手；AMF3 载荷可由
  接入层从 RTMP message 或其他帧中取出后直接调用。
