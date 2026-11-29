#ifndef AUDIT_GUARD_AUDIT_GUARD_H
#define AUDIT_GUARD_AUDIT_GUARD_H

#include <cstdint>
#include <string>
#include <vector>

// 静态核验库：对序列化后的 struct audit_rule_data 规则列表执行
// 二进制线格式边界核验、语义合规核验以及强制审计基线旁路分析。
// 仅依赖 C++17 标准库，不使用任何第三方依赖。

namespace audit_guard {

// ---------------------------------------------------------------------------
// Linux 内核 include/uapi/linux/audit.h 常量（值与内核头保持一致）
// ---------------------------------------------------------------------------

// 过滤表（struct audit_rule_data::flags）
constexpr uint32_t AUDIT_FILTER_USER = 0;
constexpr uint32_t AUDIT_FILTER_TASK = 1;
constexpr uint32_t AUDIT_FILTER_EXIT = 4;
constexpr uint32_t AUDIT_FILTER_EXCLUDE = 5;
constexpr uint32_t AUDIT_FILTER_FS = 6;

// 规则动作（struct audit_rule_data::action）
constexpr uint32_t AUDIT_NEVER = 0;
constexpr uint32_t AUDIT_ALWAYS = 2;

// 比较运算符（struct audit_rule_data::fieldflags[i]）
constexpr uint32_t AUDIT_EQUAL = 1;
constexpr uint32_t AUDIT_NOT_EQUAL = 2;
constexpr uint32_t AUDIT_GREATER_THAN = 3;
constexpr uint32_t AUDIT_LESS_THAN = 4;
constexpr uint32_t AUDIT_GREATER_THAN_OR_EQUAL = 5;
constexpr uint32_t AUDIT_LESS_THAN_OR_EQUAL = 6;
constexpr uint32_t AUDIT_BIT_MASK = 7;
constexpr uint32_t AUDIT_BIT_TEST = 8;

// 字段号（struct audit_rule_data::fields[i]）
constexpr uint32_t AUDIT_PID = 0;
constexpr uint32_t AUDIT_UID = 1;
constexpr uint32_t AUDIT_EUID = 2;
constexpr uint32_t AUDIT_SUID = 3;
constexpr uint32_t AUDIT_FSUID = 4;
constexpr uint32_t AUDIT_GID = 5;
constexpr uint32_t AUDIT_EGID = 6;
constexpr uint32_t AUDIT_SGID = 7;
constexpr uint32_t AUDIT_FSGID = 8;
constexpr uint32_t AUDIT_LOGINUID = 9;
constexpr uint32_t AUDIT_PERM = 10;
constexpr uint32_t AUDIT_ARCH = 11;
constexpr uint32_t AUDIT_MSGTYPE = 12;
constexpr uint32_t AUDIT_SUBJ_USER = 13;
constexpr uint32_t AUDIT_SUBJ_ROLE = 14;
constexpr uint32_t AUDIT_SUBJ_TYPE = 15;
constexpr uint32_t AUDIT_SUBJ_SEN = 16;
constexpr uint32_t AUDIT_SUBJ_CLR = 17;
constexpr uint32_t AUDIT_PPID = 18;
constexpr uint32_t AUDIT_OBJ_USER = 19;
constexpr uint32_t AUDIT_OBJ_ROLE = 20;
constexpr uint32_t AUDIT_OBJ_TYPE = 21;
constexpr uint32_t AUDIT_OBJ_LEV_LOW = 22;
constexpr uint32_t AUDIT_OBJ_LEV_HIGH = 23;
constexpr uint32_t AUDIT_EXIT = 24;
constexpr uint32_t AUDIT_SUCCESS = 25;
constexpr uint32_t AUDIT_PERSONALITY = 30;
constexpr uint32_t AUDIT_OBJ_UID = 109;
constexpr uint32_t AUDIT_OBJ_GID = 110;
constexpr uint32_t AUDIT_FIELD_COMPARE = 111;
constexpr uint32_t AUDIT_EXE = 112;
constexpr uint32_t AUDIT_WATCH = 105;
constexpr uint32_t AUDIT_DIR = 107;
constexpr uint32_t AUDIT_FILTERKEY = 210;

// 常用审计事件类型（用于 EXCLUDE 表与强制保留事件基线）
constexpr uint32_t AUDIT_SYSCALL = 1300;
constexpr uint32_t AUDIT_PATH = 1302;
constexpr uint32_t AUDIT_CWD = 1307;
constexpr uint32_t AUDIT_EXECVE = 1309;
constexpr uint32_t AUDIT_IPC = 1311;
constexpr uint32_t AUDIT_USER_AUTH = 1112;
constexpr uint32_t AUDIT_USER_ACCT = 1109;
constexpr uint32_t AUDIT_USER_START = 1105;
constexpr uint32_t AUDIT_KERNEL = 2000;

// 常用架构魔数（__AUDIT_ARCH_*，小端 ABI）
constexpr uint32_t AUDIT_ARCH_I386 = 0x40000003U;
constexpr uint32_t AUDIT_ARCH_X86_64 = 0xC000003EU;
constexpr uint32_t AUDIT_ARCH_AARCH64 = 0xC00000B7U;
constexpr uint32_t AUDIT_ARCH_ARM = 0x40000028U;

// 线格式几何常量
constexpr uint32_t AUDIT_RULE_SLOTS = 64;
constexpr uint32_t AUDIT_SYSCALL_CLASSES = 64;
constexpr uint32_t AUDIT_BITMAP_BITS = 2048; // 64 * 32
constexpr std::size_t AUDIT_RULE_HEADER_SIZE = 1040;

// 违规分类码
enum class ViolationCode {
  OK = 0,
  TRUNCATED_RECORD,            // 记录长度不足 1040 字节固定头
  BUFFER_TOO_SHORT,            // 声明 buflen 超出实际缓冲
  SIZE_MISMATCH,               // 记录总长度与 1040 + buflen 不一致/长度回绕
  INVALID_FIELD_COUNT,         // field_count > 64
  NONZERO_UNUSED_SLOT,         // [field_count..63] 槽位非零
  INVALID_FILTER,              // flags 不在合法过滤表集合
  INVALID_ACTION,              // action 不是 NEVER/ALWAYS
  INVALID_FIELD,               // 未知字段号
  INVALID_OPERATOR,            // fieldflags 不在合法比较掩码集合
  STRING_OVERRUN,              // 字符串字段累加消费超出 buflen
  HIDDEN_TRAILING_BYTES,       // 未被字符串字段消费的隐藏尾部字节
  EMBEDDED_NUL,                // 字符串切片内嵌 NUL
  ZERO_LENGTH_STRING,          // 字符串字段声明长度为 0
  PATH_NOT_ABSOLUTE,           // 路径字段不是绝对路径
  PATH_TRAVERSAL,              // 路径字段包含 ".." 路径穿越分量
  STRING_OPERATOR_MISMATCH,    // 字符串字段使用了 EQUAL/NOT_EQUAL 之外的运算符
  MISSING_ARCH_FILTER_BYPASS,  // EXIT 具体系统调用规则缺失 AUDIT_ARCH
  FIELD_NOT_ALLOWED_IN_FILTER, // 字段与所在过滤表不兼容
  FIELD_DUPLICATE,             // 同一 (字段,运算符,值) 重复
  FIELD_CONFLICT,              // 互斥字段在同一规则内重复/冲突
  BITMAP_OUT_OF_RANGE,         // mask 置位超出 2048 位范围（理论上不会发生，防御性检查）
  MANDATORY_EVENT_EXCLUDED,    // EXCLUDE 表屏蔽强制保留审计事件类型
  NEVER_RULE_SHADOWS_ALWAYS,   // 前置 NEVER 首匹配遮蔽后续强制 ALWAYS
  BASELINE_SYSCALL_UNCOVERED,  // 强制 (架构,系统调用) 无有效 ALWAYS 覆盖
  ROOT_EXEMPTION_FORBIDDEN,    // NEVER 规则豁免 uid==0 特权主体
  TRAILING_BYTES               // 规则列表解析后仍有剩余字节
};

const char* to_string(ViolationCode code) noexcept;

// 解析后的单个字段条件
struct FieldCondition {
  uint32_t field = 0;
  uint32_t op = 0;
  uint32_t value = 0;
  std::string text;      // 字符串字段的切片内容（不含结尾 NUL）
  bool is_string = false;
};

// 解析后的单条 audit_rule_data 规则
struct Rule {
  uint32_t flags = 0;
  uint32_t action = 0;
  uint32_t field_count = 0;
  uint32_t mask[AUDIT_SYSCALL_CLASSES] = {};
  std::vector<FieldCondition> fields;
  std::size_t record_offset = 0; // 在输入规则列表中的字节偏移
  std::size_t record_size = 0;   // 线格式记录总字节数

  bool has_syscall() const noexcept;
  bool has_field(uint32_t field) const noexcept;
  const FieldCondition* find_field(uint32_t field) const noexcept;
  std::vector<uint32_t> syscall_numbers() const;
};

// 一条违规记录
struct Violation {
  ViolationCode code = ViolationCode::OK;
  std::size_t rule_index = 0; // 规则序号；规则级之外的问题使用 0
  std::string detail;
};

// 强制监控基线（调用方提供）
struct Baseline {
  // 必须记录的 (架构 AUDIT_ARCH_*, 系统调用号) 对
  struct SyscallTarget {
    uint32_t arch;
    uint32_t syscall;
  };
  std::vector<SyscallTarget> mandatory_syscalls;

  // 必须保留、禁止被 AUDIT_FILTER_EXCLUDE 屏蔽的审计事件类型
  std::vector<uint32_t> mandatory_event_types;

  // 必须由绝对路径字段（AUDIT_DIR/AUDIT_WATCH/AUDIT_EXE）覆盖的特权路径
  std::vector<std::string> mandatory_paths;

  // 为 true 时禁止任何 NEVER 规则豁免 uid==0（root）主体
  bool forbid_root_exemption = false;
};

// 完整核验结果
struct ValidationResult {
  bool ok() const noexcept { return violations.empty(); }
  std::vector<Violation> violations;
  std::vector<Rule> rules; // 成功解析出的规则（可能伴随语义违规）
};

// 解析线格式规则列表（仅做线格式阶段核验，不做语义/基线分析）
ValidationResult parse_rules(const uint8_t* data, std::size_t size);

// 全量核验入口：线格式 -> 语义合规 -> 强制基线旁路分析
ValidationResult validate_rule_blob(const uint8_t* data,
                                    std::size_t size,
                                    const Baseline& baseline);

} // namespace audit_guard

#endif // AUDIT_GUARD_AUDIT_GUARD_H
