# AppArmor 策略静态审计库（aaudit）

`aaudit` 是一个零第三方依赖的 C++17 静态库，用于在 AppArmor 二进制
Profile 下发给内核前执行静态准入审计：

- 按 `aa_unpack` 标签树解析大端策略流，限制嵌套深度、元素数量和 payload
  长度，拒绝截断、未知标签及不匹配的 `AA_STRUCTEND` / `AA_LISTEND`。
- 从 `AA_BLOB` 中解析 yyth HFA 表集，校验 `0x1B5E783D` 魔数、8 字节对齐、
  `th_hsize` / `th_ssize` 总长度、表 ID、重复表、元素宽度及必需子表。
- 校验 `base` / `def` / `accept` 与 `num_states` 一致，`chk` / `nxt` 与
  `num_trans` 一致，`ec` 恰好包含 256 个等价类映射且类值落在转移表范围内。
- 检查默认回退链 `s -> def[s] -> ...` 最终到达状态 0，拒绝环路。
- 检查 `base[s] + ec[byte]` 的 32 位回绕、越界探测、`chk` 合法性以及命中
  转移的 `nxt` 状态范围，并拒绝接受表中的未定义权限位。
- 使用已核验 HFA 执行确定性路径匹配和可达状态 BFS，审计敏感路径变形
  （`//`、尾斜杠、`/./`、内嵌 NUL）、敏感路径写/UX 权限，以及
  `/tmp/**`、`/dev/shm/**` 中的 `W+X` 或 UX 接受状态。

## 目录结构

- `include/aaudit/`：公共头文件，入口为 `aaudit/aaudit.hpp`。
- `src/`：标签流、HFA 和路径审计实现。
- `tests/`：合法 Profile、HFA 宽度、截断、魔数、默认链环路、转移越界、
  路径变形及 `W+X` / UX 违例测试。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库目标为 `aaudit`，别名 `aaudit::aaudit`。源码和目标均使用
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。

## 公共接口

```cpp
#include <aaudit/aaudit.hpp>

aaudit::ProfileAuditOptions options;
aaudit::ProfileAuditReport report;

const aaudit::Status status =
    aaudit::audit_profile(aaudit::ByteView(profile_bytes), options, report);
if (!status.ok()) {
    // 解析/结构错误，或 ErrorCode::AuditViolation（此时 report 中仍有 findings）
}
if (!report.ok()) {
    for (const aaudit::Finding& finding : report.audit.findings) {
        // finding.code / path / state / access / detail
    }
}
```

`audit_profile()` 在发现策略安全问题时返回 `AuditViolation`，同时保留完整的
`ProfileAuditReport::audit`，便于准入服务记录并拒绝下发。

低层入口：

- `aaudit::unpack()` / `aaudit::UnpackWriter`：标签流解析和测试/工具侧编码。
- `aaudit::parse_hfa_table_set()`：仅切分 yyth 表集，不执行语义审计。
- `aaudit::validate_hfa_table_set()`：将表集转换为带界状态机并执行完整结构检查。
- `aaudit::parse_hfa()`：上述两步的组合入口。
- `aaudit::audit_hfa()`：对已核验 `Hfa` 执行默认安全基线或自定义策略审计。

## 格式假设

- `aa_unpack` 数字、名字/字符串长度及 Blob 长度默认按大端读取；可通过
  `UnpackOptions::endian` 切换。标签值与内核 `enum aa_code` 一致：
  `AA_U8=0` 到 `AA_LISTEND=10`。
- yyth 表集头为 `magic,u32 hsize,u32 ssize,u16 flags,version...`，头部和
  每个表数据按 8 字节对齐。子表头为
  `u16 id,u16 flags,u32 hilen,u32 lolen`，元素数默认等于 `lolen`；若
  `hilen != 0`，元素数为 `hilen * lolen`。
- 子表 ID 为 `ACCEPT=1, BASE=2, CHK=3, DEF=4, NXT=5, EC=6, ACCEPT2=7`。
  元素宽度 flags 接受规范值 `1/2/4`（也兼容 `8/16/32`）。
- `AA_EXEC_UX` 是审计模型中的合成接受位（bit 15）；真实 AppArmor 执行过渡
  在解析阶段需要映射到该位，或由准入服务在调用审计前完成映射。
- 默认严格拒绝所有 `base[s] + ec[c] >= num_trans` 的探测。仅当需要兼容
  依赖越界探测回退的旧 HFA 时，才应显式设置
  `HfaValidationOptions::reject_out_of_range_probes = false`。
