#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nftguard {

inline constexpr std::uint32_t NFT_REG_VERDICT = 0;
inline constexpr std::uint32_t NFT_REG_1 = 1;
inline constexpr std::uint32_t NFT_REG_2 = 2;
inline constexpr std::uint32_t NFT_REG_3 = 3;
inline constexpr std::uint32_t NFT_REG_4 = 4;
inline constexpr std::uint32_t NFT_REG32_00 = 8;
inline constexpr std::uint32_t NFT_REG32_01 = 9;
inline constexpr std::uint32_t NFT_REG32_02 = 10;
inline constexpr std::uint32_t NFT_REG32_03 = 11;
inline constexpr std::uint32_t NFT_REG32_04 = 12;
inline constexpr std::uint32_t NFT_REG32_05 = 13;
inline constexpr std::uint32_t NFT_REG32_06 = 14;
inline constexpr std::uint32_t NFT_REG32_07 = 15;
inline constexpr std::uint32_t NFT_REG32_08 = 16;
inline constexpr std::uint32_t NFT_REG32_09 = 17;
inline constexpr std::uint32_t NFT_REG32_10 = 18;
inline constexpr std::uint32_t NFT_REG32_11 = 19;
inline constexpr std::uint32_t NFT_REG32_12 = 20;
inline constexpr std::uint32_t NFT_REG32_13 = 21;
inline constexpr std::uint32_t NFT_REG32_14 = 22;
inline constexpr std::uint32_t NFT_REG32_15 = 23;

inline constexpr std::size_t NFT_REG_SIZE = 16;
inline constexpr std::size_t NFT_REG32_SIZE = 4;
inline constexpr std::size_t NFT_REG32_COUNT = 16;
inline constexpr std::size_t NFT_REG_FILE_SIZE = 64;
inline constexpr std::size_t NFT_JUMP_STACK_SIZE = 16;

inline constexpr std::uint16_t NLA_F_NESTED = 0x8000;
inline constexpr std::uint16_t NLA_F_NET_BYTEORDER = 0x4000;
inline constexpr std::uint16_t NLA_TYPE_MASK = 0x3fff;

/*
 * Root-level envelope attributes. A complete input buffer is a sequence of
 * these attributes. Each envelope contains one regular nftables attribute
 * set (table, chain, or rule).
 */
enum : std::uint16_t {
    NFTA_MESSAGE_TABLE = 1,
    NFTA_MESSAGE_CHAIN = 2,
    NFTA_MESSAGE_RULE = 3
};

enum : std::uint16_t {
    NFTA_TABLE_UNSPEC = 0,
    NFTA_TABLE_NAME = 1,
    NFTA_TABLE_FLAGS = 2,
    NFTA_TABLE_USE = 3,
    NFTA_TABLE_HANDLE = 4,
    NFTA_TABLE_PAD = 5,
    NFTA_TABLE_USERDATA = 6,
    NFTA_TABLE_OWNER = 7
};

enum : std::uint16_t {
    NFTA_CHAIN_UNSPEC = 0,
    NFTA_CHAIN_TABLE = 1,
    NFTA_CHAIN_HANDLE = 2,
    NFTA_CHAIN_NAME = 3,
    NFTA_CHAIN_HOOK = 4,
    NFTA_CHAIN_POLICY = 5,
    NFTA_CHAIN_USE = 6,
    NFTA_CHAIN_TYPE = 7,
    NFTA_CHAIN_COUNTERS = 8,
    NFTA_CHAIN_PAD = 9,
    NFTA_CHAIN_FLAGS = 10,
    NFTA_CHAIN_ID = 11,
    NFTA_CHAIN_USERDATA = 12,
    NFTA_CHAIN_OWNER = 13
};

enum : std::uint16_t {
    NFTA_HOOK_HOOKNUM = 1,
    NFTA_HOOK_PRIORITY = 2,
    NFTA_HOOK_DEV = 3
};

enum : std::uint16_t {
    NFTA_RULE_UNSPEC = 0,
    NFTA_RULE_TABLE = 1,
    NFTA_RULE_CHAIN = 2,
    NFTA_RULE_HANDLE = 3,
    NFTA_RULE_EXPRESSIONS = 4,
    NFTA_RULE_COMPAT = 5,
    NFTA_RULE_POSITION = 6,
    NFTA_RULE_USERDATA = 7,
    NFTA_RULE_ID = 8,
    NFTA_RULE_POSITION_ID = 9,
    NFTA_RULE_CHAIN_ID = 10
};

enum : std::uint16_t {
    NFTA_LIST_ELEM = 1
};

enum : std::uint16_t {
    NFTA_EXPR_UNSPEC = 0,
    NFTA_EXPR_NAME = 1,
    NFTA_EXPR_DATA = 2
};

enum : std::uint16_t {
    NFTA_DATA_UNSPEC = 0,
    NFTA_DATA_VALUE = 1,
    NFTA_DATA_VERDICT = 2
};

enum : std::uint16_t {
    NFTA_VERDICT_UNSPEC = 0,
    NFTA_VERDICT_CODE = 1,
    NFTA_VERDICT_CHAIN = 2
};

enum : std::uint16_t {
    NFTA_PAYLOAD_UNSPEC = 0,
    NFTA_PAYLOAD_DREG = 1,
    NFTA_PAYLOAD_BASE = 2,
    NFTA_PAYLOAD_OFFSET = 3,
    NFTA_PAYLOAD_LEN = 4,
    NFTA_PAYLOAD_SREG = 5,
    NFTA_PAYLOAD_CSUM_TYPE = 6,
    NFTA_PAYLOAD_CSUM_OFFSET = 7,
    NFTA_PAYLOAD_CSUM_FLAGS = 8
};

enum : std::uint16_t {
    NFTA_META_UNSPEC = 0,
    NFTA_META_KEY = 1,
    NFTA_META_DREG = 2,
    NFTA_META_SREG = 3
};

enum : std::uint16_t {
    NFTA_IMMEDIATE_UNSPEC = 0,
    NFTA_IMMEDIATE_DREG = 1,
    NFTA_IMMEDIATE_DATA = 2,
    NFTA_IMMEDIATE_DATA_LEN = 3,
    NFTA_IMMEDIATE_DATA_TYPE = 4
};

enum : std::uint16_t {
    NFTA_CMP_UNSPEC = 0,
    NFTA_CMP_SREG = 1,
    NFTA_CMP_OP = 2,
    NFTA_CMP_DATA = 3,
    NFTA_CMP_DATA_LEN = 4
};

enum : std::uint16_t {
    NFTA_BITWISE_UNSPEC = 0,
    NFTA_BITWISE_SREG = 1,
    NFTA_BITWISE_DREG = 2,
    NFTA_BITWISE_LEN = 3,
    NFTA_BITWISE_MASK = 4,
    NFTA_BITWISE_XOR = 5,
    NFTA_BITWISE_OP = 6,
    NFTA_BITWISE_DATA = 7,
    NFTA_BITWISE_DATA_LEN = 8,
    NFTA_BITWISE_SIZE = 9
};

enum : std::uint16_t {
    NFTA_LOOKUP_UNSPEC = 0,
    NFTA_LOOKUP_SET = 1,
    NFTA_LOOKUP_SREG = 2,
    NFTA_LOOKUP_DREG = 3,
    NFTA_LOOKUP_FLAGS = 4,
    NFTA_LOOKUP_VERDICT = 5,
    NFTA_LOOKUP_LEN = 6
};

enum : std::uint16_t {
    NFTA_BYTEORDER_UNSPEC = 0,
    NFTA_BYTEORDER_SREG = 1,
    NFTA_BYTEORDER_DREG = 2,
    NFTA_BYTEORDER_OP = 3,
    NFTA_BYTEORDER_LEN = 4,
    NFTA_BYTEORDER_SIZE = 5
};

enum : std::uint16_t {
    NFTA_COUNTER_UNSPEC = 0,
    NFTA_COUNTER_BYTES = 1,
    NFTA_COUNTER_PACKETS = 2
};

enum : std::int32_t {
    NFT_DROP = 0,
    NFT_ACCEPT = 1,
    NFT_CONTINUE = -1,
    NFT_BREAK = -2,
    NFT_JUMP = -3,
    NFT_GOTO = -4,
    NFT_RETURN = -5
};

enum class ExpressionType {
    Payload,
    Meta,
    Immediate,
    Cmp,
    Bitwise,
    Lookup,
    Byteorder,
    Counter
};

std::string_view to_string(ExpressionType type) noexcept;

enum class VerdictCode : std::int32_t {
    Drop = NFT_DROP,
    Accept = NFT_ACCEPT,
    Continue = NFT_CONTINUE,
    Jump = NFT_JUMP,
    Goto = NFT_GOTO,
    Return = NFT_RETURN
};

std::string_view to_string(VerdictCode code) noexcept;

struct Verdict {
    VerdictCode code = VerdictCode::Continue;
    std::string chain;
};

struct Expression {
    ExpressionType type = ExpressionType::Counter;

    std::uint32_t sreg = 0;
    std::uint32_t dreg = 0;
    std::uint32_t base = 0;
    std::uint32_t offset = 0;
    std::uint32_t key = 0;
    std::uint32_t op = 0;
    std::uint32_t len = 0;
    std::uint32_t size = 0;

    std::string set;
    std::vector<std::uint8_t> data;
    std::vector<std::uint8_t> mask;
    std::vector<std::uint8_t> xor_data;
    std::optional<Verdict> verdict;

    std::uint64_t counter_bytes = 0;
    std::uint64_t counter_packets = 0;
    std::size_t source_offset = 0;
};

struct Rule {
    std::string table;
    std::string chain;
    std::uint64_t handle = 0;
    std::vector<Expression> expressions;
    std::size_t source_offset = 0;
};

struct Chain {
    std::string table;
    std::string name;
    bool is_base_chain = false;
    std::uint32_t hook_number = 0;
    std::uint32_t priority = 0;
    std::uint32_t flags = 0;
    std::optional<VerdictCode> policy;
    std::size_t source_offset = 0;
};

struct Table {
    std::string name;
    std::uint32_t flags = 0;
    std::uint64_t handle = 0;
    std::size_t source_offset = 0;
};

struct Ruleset {
    std::vector<Table> tables;
    std::vector<Chain> chains;
    std::vector<Rule> rules;
};

enum class DiagnosticCode {
    INVALID_NLATTR,
    NLATTR_OVERFLOW,
    NLATTR_OUT_OF_BOUNDS,
    NLATTR_PADDING_NONZERO,
    MISSING_ATTRIBUTE,
    DUPLICATE_ATTRIBUTE,
    UNKNOWN_ATTRIBUTE,
    INVALID_ATTRIBUTE_LENGTH,
    INVALID_ATTRIBUTE_VALUE,
    UNKNOWN_EXPRESSION,
    PAYLOAD_OUT_OF_BOUNDS,
    REG_OUT_OF_BOUNDS,
    VERDICT_REG_STORE,
    VERDICT_REG_LOAD,
    REG_TYPE_MISMATCH,
    UNINITIALIZED_REGISTER,
    LENGTH_ALIGNMENT,
    INVALID_VERDICT,
    UNKNOWN_CHAIN,
    JUMP_TO_BASE_CHAIN,
    JUMP_CYCLE,
    JUMP_STACK_OVERFLOW,
    UNREACHABLE_DROP,
    DUPLICATE_TABLE,
    DUPLICATE_CHAIN
};

std::string_view to_string(DiagnosticCode code) noexcept;

struct Diagnostic {
    DiagnosticCode code = DiagnosticCode::INVALID_NLATTR;
    std::string message;
    std::string table;
    std::string chain;
    std::size_t offset = 0;
    std::optional<std::size_t> rule_index;
    std::optional<std::size_t> expression_index;
};

/*
 * This view is deliberately C++17-only and is never retained by the library.
 * Callers must keep the backing buffer alive for the duration of a decode or
 * validate call.
 */
class ByteView {
public:
    constexpr ByteView() noexcept = default;
    constexpr ByteView(const std::uint8_t* bytes, std::size_t length) noexcept
        : data_(bytes), size_(length) {}

    ByteView(const std::vector<std::uint8_t>& bytes) noexcept
        : data_(bytes.data()), size_(bytes.size()) {}

    constexpr const std::uint8_t* data() const noexcept { return data_; }
    constexpr std::size_t size() const noexcept { return size_; }
    constexpr bool empty() const noexcept { return size_ == 0; }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

struct Policy {
    std::uint32_t max_header_read_size = 512;
    std::size_t max_jump_depth = NFT_JUMP_STACK_SIZE;
    bool audit_unreachable_drop = true;
};

struct DecodeResult {
    Ruleset ruleset;
    std::vector<Diagnostic> diagnostics;

    bool ok() const noexcept { return diagnostics.empty(); }
};

struct ValidationReport {
    Ruleset ruleset;
    std::vector<Diagnostic> diagnostics;

    bool ok() const noexcept { return diagnostics.empty(); }
};

DecodeResult decode(ByteView input);
ValidationReport validate(ByteView input, const Policy& policy = Policy{});
ValidationReport validate(const Ruleset& ruleset, const Policy& policy = Policy{});

}  // namespace nftguard
