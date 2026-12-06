# CTF v2/v3 静态漏洞检测库

纯 C++17 标准库实现的 CTF 字典准入检查器，用于在镜像/调试元数据进入解析链前
拒绝倒置或越界段、畸形变长记录、危险类型图及损坏字符串表。输入应当是已经解压的
完整 CTF 容器字节流。

## 接口

```cpp
#include "ctfcheck/ctf_check.h"

ctfcheck::Report report = ctfcheck::check(bytes.data(), bytes.size());
if (!report.accepted()) {
    for (const auto& finding : report.findings) {
        // finding.code / finding.type_id / finding.offset / finding.message
    }
}
```

`Report` 同时返回版本、端序、flags、类型数量；每个 `Finding` 都带有错误码、
相关类型 ID 和容器内绝对字节偏移。输入错误通过返回值报告，所有读取均先做边界检查。

## 检测范围

- 头部：`0xCFF1` 魔数、v2/v3、36 字节头、大小端自动识别。
- 段布局：`lbloff <= objtoff <= funcoff <= typeoff <= stroff`、
  `stroff + strlen` 的 32 位回绕、容器边界及 v2/v3 各段对齐要求。
- 类型遍历：短/长头、kind 1-13、isroot、vlen、v2/v3 的 `ctt_info` 位布局、
  大尺寸 `ctt_lsizehi/lsizelo`。
- 尾随数据：integer/float 编码、array、function 参数、struct/union 成员、
  v2/v3 长成员、enum、v2 function 4 字节对齐填充；所有 `vlen * record_size`
  使用 64 位检查乘法并核对 `stroff` 边界。
- ID 图：类型按 `1..N` 编号；检查类型、成员、数组、函数、标签、对象和函数段
  的所有引用。三色迭代遍历仅对限定符链、`STRUCT`/`UNION` 成员和数组内容建强边，
  因此合法指针自引用/链表不会被误报，限定符值与值包含环路会被拒绝。
- 字符串：类型名、成员名、枚举名、标签名和父名称偏移必须落在
  `[0, strlen)`，引用字符串必须终止，字符串表最后一字节必须为 `\0`。

## 构建与测试

```sh
./build.sh
```

或直接使用 CMake：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试覆盖合法 v2/v3（含合法指针链表、大小端、长头/长成员、函数、数组和枚举）以及
段倒置、段未对齐、字符串段回绕、超长 vlen、未定义 kind、限定符/值包含环路、
ID 越界、字符串越界、缺 NUL 和类型段残余字节等拒绝场景。
