# te_integrity

纯 C++17 标准库实现的 AIX Trusted Execution（TE）签名策略数据库（TSD）解析与运行时完整性裁决库。核心库不依赖 OpenSSL、Boost 或第三方日志/JSON 库，SHA-256、路径守卫、策略状态机与 TSD 解析均内置。

## 能力

- 内置增量 SHA-256，支持内存数据与流式文件摘要。
- 解析逐行 TSD 记录：规范路径、owner、group、mode（含 SUID/SGID）、文件大小、SHA-256、签名与可信状态。
- 每条记录通过注入的验签回调校验确定性的签名载荷；签名回调异常不会逃逸。
- 拒绝相对路径、`.`/`..`、重复分隔符、尾随 `/`、反斜杠、控制字符、逃逸可信根和任意符号链接路径。
- 按规范化后的真实路径拒绝重复记录，防止后记录覆盖前记录。
- 不可逆策略锁 `LOCK_KERN_POLICIES`，锁后拒绝关闭任意检查、放宽 `STOP_*`、清空/删除/重新加载 TSD。
- 对执行、共享库装载、脚本打开分别使用 `CHKEXEC`、`CHKSHLIB`、`CHKSCRIPT`。
- 每次裁决重新读取文件元数据、大小与摘要，检查 owner/group、权限位、SUID/SGID、大小和 SHA-256。
- TSD 提交使用策略写租约：策略锁定与 TSD 替换线性化，避免“解析时未锁、提交时已锁”的竞态。

## 目录

```text
include/te_integrity.hpp                 总入口头文件
include/te_integrity/common.hpp          状态码与 Status
include/te_integrity/sha256.hpp          SHA-256
include/te_integrity/policy.hpp          策略标志与不可逆锁
include/te_integrity/path_guard.hpp      规范路径与可信根守卫
include/te_integrity/tsd.hpp             TSD 解析器与策略数据库
include/te_integrity/file_inspector.hpp  实时文件探针接口
include/te_integrity/adjudicator.hpp     运行时裁决器
src/                                     实现
tests/test_te_integrity.cpp              自包含单元测试
```

## 构建与测试

```sh
cmake -S . -B build -DTEI_BUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

可选 `-DTEI_WARNINGS_AS_ERRORS=ON` 开启 `-Werror` / `/WX`。库支持 `cmake --install`。

## TSD 行格式

一条记录占一行；字段以空白或 `|` 分隔；首字段可为位置路径，也可使用 `path=`。包含空白的值可用双引号包裹，引号内支持 `\"` 与 `\\`。以 `#` 开始的整行是注释。

```text
# path owner group mode suid sgid size sha256 signature
path="/usr/bin/tool" owner=root group=system mode=0755 suid=0 sgid=0 size=123456 sha256=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef signature=AbCd...
```

必填字段为 `path`、`owner`、`group`、`mode`、`size`、`sha256`、`signature`。`suid` 与 `sgid` 可省略，由 mode 的 `04000`/`02000` 位推导；若显式提供则必须与 mode 一致。

字段别名：

- `owner` / `user` / `uid`
- `group` / `gid`
- `mode` / `perm` / `permissions`
- `suid` / `setuid`
- `sgid` / `setgid`
- `size` / `filesize`
- `sha256` / `hash` / `digest`
- `signature` / `sig`

约束：

- 路径必须为以 `/` 开头的规范绝对路径，可信根内解析后不得改变相对路径，且不得经过符号链接。
- `mode` 为八进制，最大 `07777`。
- `sha256` 必须恰好 64 个十六进制字符，解析后统一小写。
- 未知字段、重复字段、重复规范路径、矛盾 SUID/SGID 均为错误，整次加载原子失败。
- `allow_untrusted=true` 可保留验签失败的条目但标记 `signature_trusted=false`；默认直接拒绝该条目。

签名载荷固定为以下 UTF-8 文本；验签回调接收该载荷与原始 signature 值：

```text
te-tsd-record-v1
path=<canonical-path>
owner=<owner>
group=<group>
mode=0<octal-mode>
suid=<0|1>
sgid=<0|1>
size=<decimal-size>
sha256=<lowercase-digest>
```

## 策略语义

默认启用 `CHKEXEC`、`CHKSHLIB`、`CHKSCRIPT`、`STOP_UNTRUSTED`、`STOP_ON_CHKFAIL`，`LOCK_KERN_POLICIES` 未启用。

| 标志 | 行为 |
| --- | --- |
| `CHKEXEC` | 控制 `Execute` 裁决；关闭时直接放行 |
| `CHKSHLIB` | 控制 `LoadSharedLibrary` 裁决 |
| `CHKSCRIPT` | 控制 `OpenScript` 裁决 |
| `STOP_UNTRUSTED` | 启用时拒绝 TSD 中不存在或签名为不可信的路径；关闭时容许继续 |
| `STOP_ON_CHKFAIL` | 启用时拒绝元数据缺失/不一致与摘要不一致；关闭时容许并返回失败错误码 |
| `LOCK_KERN_POLICIES` | 单向锁止，置位后不可清除 |

锁定后：

- `disable(CHKEXEC/CHKSHLIB/CHKSCRIPT/STOP_*)` 全部返回 `POLICY_LOCKED`。
- `set(LOCK_KERN_POLICIES, false)` 返回 `POLICY_LOCKED`。
- `TsdDatabase::load_text/load_file/clear/erase` 全部立即返回 `POLICY_LOCKED`，不改动已加载策略。
- 仍可查询 TSD 和继续裁决，且允许启用更严格检查或 `STOP_*`。

生产集成应在成功加载 TSD 后立即 `policy.lock()`，之后才开放执行入口。

## 运行时裁决

`Adjudicator` 的顺序为：

1. 读取一次策略快照并检查操作对应的 `CHK*` 标志。
2. 将请求路径解析到可信根内的真实规范路径；相对路径、符号链接、根外路径始终拒绝，不受 `STOP_ON_CHKFAIL` 影响。
3. 以规范路径精确查找 TSD；缺失或签名不可信时按 `STOP_UNTRUSTED` 处理。
4. 调用 `FileInspector` 重新读取文件快照。
5. 比对大小、owner、group、低 9 位权限、完整 SUID/SGID 位和 SHA-256；失败按 `STOP_ON_CHKFAIL` 处理。

## 集成示例

```cpp
#include "te_integrity.hpp"

te_integrity::PolicyState policy;
te_integrity::TsdDatabase database(policy, "/");

te_integrity::TsdLoadOptions options;
options.verifier = [](const std::string& payload, const std::string& signature) {
    return verify_with_provisioned_key(payload, signature);
};

auto loaded = database.load_file("/etc/security/tsd/tsd.dat", options);
if (!loaded.status.ok()) {
    return handle_policy_error(loaded.status);
}

auto locked = policy.lock();
if (!locked.ok()) {
    return handle_policy_error(locked);
}

auto inspector = te_integrity::make_standard_file_inspector(
    [](const std::string& path, te_integrity::FileSnapshot& snapshot) {
        return host_stat_supplement(path, snapshot);
    });

te_integrity::Adjudicator adjudicator(policy, database, inspector);
auto decision = adjudicator.adjudicate(
    te_integrity::AdjudicationOperation::Execute, "/usr/bin/tool");

if (!decision.allowed) {
    block_operation(decision.code, decision.reason);
}
```

### 文件探针与标准库边界

C++17 `std::filesystem` 可移植地提供路径、类型、文件大小和低 9 位权限，但不暴露数字 UID/GID、SUID/SGID 或用户/组名。因此 `FileSnapshot` 使用显式可用性标记：

- `owner_known` / `group_known`：宿主必须通过 `MetadataSupplement` 或自定义 `FileInspector` 填充。
- `special_bits_known`：为 true 时 `mode` 必须包含完整 `07777`；否则裁决器按失败处理。
- 未知元数据在默认 `STOP_ON_CHKFAIL` 下会被拒绝，避免静默放行。

内核宿主应以同一文件描述符完成元数据采集与摘要读取，避免路径在检查与哈希之间被替换的 TOCTOU 窗口。`PathGuard` 的符号链接拒绝是基础防线，不能替代 fd 级一致性。

## 测试覆盖

单元测试覆盖：

- SHA-256 标准向量与增量输入。
- TSD 字段解析、Base64 风格签名 token、签名拒绝/不可信状态。
- 相对路径、`..`、重复分隔符、可信根逃逸与符号链接逃逸。
- 重复规范路径覆盖拒绝。
- 锁后策略降级、TSD 重载/清空/删除拒绝。
- 非 TSD 路径执行拒绝、SUID 位变化拒绝、owner 变化拒绝、摘要同长度篡改拒绝。
- `STOP_UNTRUSTED` 与 `STOP_ON_CHKFAIL` 的开关语义。
