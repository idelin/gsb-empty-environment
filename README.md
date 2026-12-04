# gsb-rpc-audit — DCE/RPC NDR/NDR64 静态漏洞检测库

纯 C++17 标准库实现、零外部依赖的 DCE/RPC（MS-RPCE v5.0）协议探针审计库，
面向企业内网 IDS / RPC 防火墙的直接嵌入。库在**不执行任何目标 Stub** 的前提下，
对 PDU 分片层与内嵌 NDR32/NDR64 编组流做有界解析、重组与模式遍历，输出带
偏移、类型、路径、`call_id`、`context_id` 与严重级别的结构化告警。

## 能力概览

- **PDU 分片层**：按 `packed_drep`（`drep[0] & 0x10`）选择字节序解析 16 字节头
  （`rpc_vers=5`、`rpc_vers_minor=0`、`PTYPE`、`pfc_flags`、`frag_length`、
  `auth_length`、`call_id`）；校验版本/类型/保留标志。
- **重组与走私拦截**：按 `call_id` 分组、首尾片状态机与重组预算；捕获
  `frag_length < 16 + auth_length` 下溢、声明长度超出捕获缓冲、分片间
  `packed_drep` 突变、缺首片/重复首片/末片后残留、`call_id` 复用与交错走私。
- **认证与会话**：解析尾部 `sec_trailer` 公共头（`auth_type/auth_level/
  auth_pad_length/auth_reserved/auth_context_id`），跟踪会话峰值认证级别，
  拦截 `PKT_PRIVACY(6) -> NONE(1)` 降级、分片间 `auth_level` 不一致与低于
  策略最小值；解析 `Bind/Alter_Context` 上下文列表，检测同一 `p_cont_id`
  的传输语法切换（NDR32 `8a885d04-1ceb-11c9-9fe8-08002b104860` ↔ NDR64
  `71710533-beba-4937-8319-b5dbef9ccc36`）。
- **NDR 编组审计层**：Schema DSL 驱动遍历标量/枚举、定长/一致性/可变/
  一致性可变数组、NDR 字符串、结构体、自描述联合体、`Unique`/`Full` 指针与
  20 字节 Context Handle；区分 NDR32 的 4 字节与 NDR64 的 8 字节计数/指针槽
  及对齐规则，校验对齐填充为零。
- **内存破坏类判定**：`MaxCount * elem_size` 的 32/64 位回绕模拟、
  `Offset + ActualCount > MaxCount`（含加法溢出）、元素区超出剩余长度、
  字符串缺 NUL 终止符、数组元素预算上限。
- **指针图安全**：Full Pointer Referent ID 表 + 延迟引用队列按线上顺序消费；
  阻断 Referent 环（DFS 三色）、同一 Referent ID 跨类型别名、节点数/链深
  超预算的 DAG 炸弹。
- **句柄与策略**：Context Handle 保留 `Attributes` 非零、全零 UUID、
  未签发/跨会话句柄注入；策略黑名单阻断高危 `(Interface UUID, Opnum)`；
  非法判别值/枚举值、尾随字节均告警。

## 目录结构

```
include/gsb/rpc_audit.hpp   公共 API（类型、策略、Schema DSL、RpcAuditor）
src/uuid.cpp                UUID 编解码、语法/PTYPE/认证级别/告警元数据
src/schema.cpp              Schema 构建器与 flavor 感知的对齐/步长/签名
src/ndr_walker.cpp          NDR/NDR64 递归遍历、算术护栏、Referent 图分析
src/pdu_layer.cpp           PDU 头解析、分片重组、认证跟踪、上下文表
src/rpc_audit.cpp           RpcAuditor 门面、请求/响应编排、句柄注册表
src/rpc_audit_internal.hpp  内部有界 Reader 与层间接口
tests/                      零依赖迷你测试框架 + 报文构建器 + 33 个用例
examples/basic_audit.cpp    可编译的嵌入用法演示
CMakeLists.txt              静态库 + 测试 + 示例（无 FetchContent/外部依赖）
```

## 构建与测试

要求 C++17 编译器（Apple Clang / Clang / GCC / MSVC）与 CMake ≥ 3.16，
**不依赖任何第三方库**。

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure

# 或直接运行测试二进制 / 示例
./build/tests/rpc_audit_tests
./build/examples/basic_audit
```

可选开关：`-DRPC_AUDIT_BUILD_TESTS=OFF`、`-DRPC_AUDIT_BUILD_EXAMPLES=OFF`。
在 macOS 沙箱中若 `/usr/bin/ar` 是失效的 xcode-select 占位程序，
`CMakeLists.txt` 会自动改用 `/Library/Developer/CommandLineTools/usr/bin/ar`。

## 快速嵌入

```cpp
#include "gsb/rpc_audit.hpp"
using namespace gsb::rpc;

AuditPolicy policy;                 // 可调预算、严格序、填充校验、句柄绑定等
policy.block_operation(Uuid::parse("12345678-1234-4567-89ab-cdef01234567"), 42);

RpcAuditor auditor(policy);
auto& schema = auditor.schema();

const Type* point = schema.structure("Point", {
    NdrSchema::field("x", schema.int32("x")),
    NdrSchema::field("y", schema.int32("y")),
});
const Type* points = schema.conformant_varying_array(point);
const Type* request = schema.structure("ArrayReq", {
    NdrSchema::field("tag", schema.uint32("tag")),
    NdrSchema::field("points", points),
});

Uuid iface = Uuid::parse("12345678-1234-4567-89ab-cdef01234567");
auditor.register_operation(iface, 1, request, nullptr, "ArrayOp");

auditor.set_session(7);                          // 当前审计会话
auditor.learn_context_handle(handle_uuid);        // 服务器签发的句柄

// 按捕获顺序喂入每个 PDU/分片（16 字节头包含在内）；状态在 auditor 内维持。
AuditReport report = auditor.audit_pdu(pdu_bytes, pdu_len);
for (const Alert& alert : report.alerts) {
    // alert.code / code_name / severity / offset / type / path / message
    // alert.call_id / alert.context_id
}
if (!report.clean()) { /* 阻断/告警/留证 */ }

// 也可绕过 PDU 直接审计 Stub：
AuditReport stub_report =
    auditor.audit_stub(request, NdrSyntax::Ndr32, stub, stub_len);
```

宿主通常从 IDL/类型库派生 Schema 并注册 `(Interface UUID, Opnum) -> 根类型`；
未注册 Schema 的操作仍执行全部 PDU/会话层检查与黑名单判定。`audit_capture()`
可按声明的 `frag_length` 切分背靠背 PDU 流。

## 告警代码（节选）

| 层 | AlertCode | 触发条件 |
| --- | --- | --- |
| PDU | `FRAG_LENGTH_UNDERFLOW` | `frag_length < 16 + auth_length` |
| PDU | `FRAG_LENGTH_EXCEEDS_BUFFER` | 声明长度大于实际缓冲 |
| PDU | `PACKED_DREP_MUTATION` | 同一 `call_id` 分片间 drep 变化 |
| PDU | `CALL_ID_INTERLEAVE` / `CALL_ID_REUSE` | 开放重组中插入异 call_id / 完成后复用 |
| PDU | `FRAGMENT_WITHOUT_FIRST` / `DUPLICATE_FIRST_FRAG` / `FRAGMENT_AFTER_LAST` | 首尾片状态违规 |
| PDU | `REASSEMBLY_BUDGET_EXCEEDED` | 重组体超过 `max_reassembly_bytes` |
| PDU | `AUTH_DOWNGRADE` / `AUTH_LEVEL_TOO_LOW` / `AUTH_LEVEL_FRAGMENT_MISMATCH` | 认证级别降级/过低/分片不一致 |
| PDU | `ALTER_CONTEXT_SYNTAX_SWITCH` | Alter_Context 改变已协商传输语法 |
| PDU | `UNKNOWN_CONTEXT_ID` / `BIND_CONTEXT_MALFORMED` | 上下文未绑定或列表截断 |
| PDU | `BLOCKED_INTERFACE_OPNUM` | 命中策略 `(UUID, opnum)` 黑名单 |
| NDR | `COUNT_SIZE_WRAP` | `MaxCount * elem_size` 32/64 位回绕 |
| NDR | `ARRAY_BOUNDS_VIOLATION` | `Offset + ActualCount > MaxCount` 或加法回绕 |
| NDR | `BUFFER_OVERRUN` | 读取/元素区超出剩余长度 |
| NDR | `STRING_MISSING_TERMINATOR` | 字符串末码元非 NUL |
| NDR | `ALIGNMENT_PADDING_NONZERO` | 对齐填充字节非零 |
| NDR | `BAD_DISCRIMINANT` / `INVALID_ENUM_VALUE` | 非法联合体判别值/枚举值 |
| NDR | `TRAILING_BYTES` | 根类型消费后仍有尾随字节 |
| NDR | `POINTER_CYCLE` | Referent 图存在环 |
| NDR | `POINTER_ALIAS_TYPE_MISMATCH` | 同一 Referent ID 绑定不兼容类型 |
| NDR | `DAG_BOMB_BUDGET_EXCEEDED` | Referent 节点数/链深超预算 |
| NDR | `CONTEXT_HANDLE_RESERVED_NONZERO` | 句柄 Attributes 保留字段非零 |
| NDR | `CONTEXT_HANDLE_ZERO_UUID` | 句柄 UUID 全零 |
| NDR | `CONTEXT_HANDLE_CROSS_SESSION` | 句柄未签发或属于其他会话 |

完整枚举见 `include/gsb/rpc_audit.hpp` 的 `AlertCode`，名称表见
`src/uuid.cpp` 的 `alert_code_name()`。

## 测试覆盖矩阵

`tests/` 自带无依赖断言框架与报文构造器（`tests/packet_builder.hpp`、
`tests/demo_schema.hpp`），共 35 个用例、121 项断言：

| 要求场景 | 测试用例 |
| --- | --- |
| 合法流放行 | `pdu_legal_bind_populates_context_table`、`ndr_legal_conformant_varying_array_passes`、`ndr_legal_conformant_array_and_string_and_padding`、`engine_legal_full_session_ndr32_fragmented_then_ndr64`、`engine_capture_blob_legal_session_with_fragments` |
| 分片走私 | `pdu_frag_length_underflow_blocked`、`pdu_declared_length_exceeds_capture`、`pdu_truncated_declared_length_with_auth_is_bounds_safe`、`pdu_packed_drep_mutation_between_fragments`、`pdu_call_id_interleave_smuggling`、`pdu_fragment_without_first_flag`、`pdu_call_id_reuse_after_completion`、`pdu_reassembly_budget_enforced` |
| 认证降级 | `pdu_auth_downgrade_privacy_to_none_with_syntax_switch`、`pdu_auth_level_mismatch_across_fragments` |
| 整数溢出/越界 | `ndr_count_product_wrap_32bit`、`ndr_count_product_wrap_64bit`、`ndr_offset_plus_actual_exceeds_max`、`ndr_array_exceeds_remaining_buffer`、`ndr_string_missing_terminator` |
| 指针环与别名 | `ndr64_pointer_slots_and_alignment_walk`、`engine_pointer_cycle_detected_through_operation_binding`、`engine_same_referent_id_cross_type_alias` |
| DAG 炸弹 | `engine_dag_bomb_referent_node_budget` |
| 句柄混淆 | `engine_context_handle_confusion_alerts` |
| 其他拦截 | `ndr_nonzero_alignment_padding_flagged`、`ndr_trailing_bytes_flagged`、`ndr_union_discriminant_validation`、`ndr_illegal_enum_value`、`engine_blocked_high_risk_interface_opnum`、`engine_request_unknown_context_id`、`pdu_truncated_header_and_bad_version`、`pdu_response_fault_and_bind_ack_types_recognized`、`pdu_capture_stream_split_by_frag_length`、`engine_policy_knob_disables_interleave_strictness` |

已在 Apple Clang 21（C++17，`-Wall -Wextra -Wpedantic` 零警告）下通过
普通构建、CTest 与 AddressSanitizer + UndefinedBehaviorSanitizer 构建。

## 设计说明与边界

- NDR 指针/数组计数在线上以 flavor 宽度编码：NDR32 为 4 字节、NDR64 为
  8 字节；对齐按类型自然宽度（`u16→2`、`u32/f32/指针槽→4/8`、
  `u64/f64→8`、Context Handle 首字段 `u32→4`）。
- NDR 指针 Referent 数据按线序延迟排布：walker 先线性消费内联区域并把
  新 Referent 入队，再按遇到顺序消费延迟体；随后在完整 Referent 图上做
  环/别名/深度分析，保证告警偏移与真实字节位置一致且不会按恶意计数分配
  巨型数组。
- 所有读取均有边界检查；计数乘法使用内建溢出检查；遍历元素数受
  `max_array_elements`、Schema 深度、Referent 预算与重组预算约束。
- 本库是**静态审计器**：不加载、不调用目标 Stub，也不替代带类型库的完整
  IDL 编译器；宿主提供的 Schema 越精确，可审计的深层类型越多。PDU/会话层
  检查不依赖 Schema。
