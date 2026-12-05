// SPDX-License-Identifier: MIT
//
// send/send.hpp — 零外部依赖的 SEND (RFC 3971) / CGA (RFC 3972) 校验库。
//
// 本头文件是库的唯一公共入口，提供：
//   1. ICMPv6 邻居发现报文中 SEND 选项 (CGA=11 / RSA Signature=12 /
//      Timestamp=13 / Nonce=14) 的解析；
//   2. RFC 3972 CGA 地址核验 (Collision Count、Subnet Prefix、Hash1、
//      Sec 策略下限、Hash2 前导零工作量证明)；
//   3. RFC 3971 RSA Signature 选项的规范化签名数据构造与回调验签；
//   4. RFC 3971 §5.3.4 时间戳/防重放状态机 (TSlast/RDlast、Delta、
//      Fuzz、Drift) 与一次性 Nonce 跟踪；
//   5. 面向 NS/NA/RA 的一站式 SendValidator 流水线；
//   6. 供报文构造/测试使用的选项编码与 ICMPv6 校验和工具。
//
// 密码学原语 (SHA-1/SHA-256、RSA/ECDSA 等) 全部通过 CryptoCallbacks
// 注入，库本身不链接任何加密库，可直接嵌入双栈接入网关的 C++17 协议栈。

#pragma once
#ifndef SEND_CGA_SEND_HPP
#define SEND_CGA_SEND_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace send {

// ---------------------------------------------------------------------------
// 基础字节视图与大端编解码
// ---------------------------------------------------------------------------

// 非拥有式字节区间，替代 C++20 的 std::span，便于在 C++17 下零依赖使用。
class ByteView {
public:
    static constexpr std::size_t npos = static_cast<std::size_t>(-1);

    ByteView() = default;
    ByteView(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}

    template <std::size_t N>
    ByteView(const std::array<std::uint8_t, N>& a) : data_(a.data()), size_(N) {}
    ByteView(const std::vector<std::uint8_t>& v) : data_(v.data()), size_(v.size()) {}
    ByteView(const std::string& s)
        : data_(reinterpret_cast<const std::uint8_t*>(s.data())), size_(s.size()) {}

    const std::uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }
    std::uint8_t operator[](std::size_t i) const noexcept { return data_[i]; }
    const std::uint8_t* begin() const noexcept { return data_; }
    const std::uint8_t* end() const noexcept { return data_ + size_; }

    ByteView subspan(std::size_t offset, std::size_t count = npos) const noexcept {
        if (offset >= size_) return ByteView();
        std::size_t remaining = size_ - offset;
        if (count == npos || count > remaining) count = remaining;
        return ByteView(data_ + offset, count);
    }

    bool equals(ByteView other) const noexcept;

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

std::uint16_t loadBe16(const std::uint8_t* p) noexcept;
std::uint32_t loadBe32(const std::uint8_t* p) noexcept;
std::uint64_t loadBe64(const std::uint8_t* p) noexcept;
void storeBe16(std::uint8_t* p, std::uint16_t v) noexcept;
void storeBe32(std::uint8_t* p, std::uint32_t v) noexcept;
void storeBe64(std::uint8_t* p, std::uint64_t v) noexcept;
void appendBe16(std::vector<std::uint8_t>& out, std::uint16_t v);
void appendBe32(std::vector<std::uint8_t>& out, std::uint32_t v);
void appendBe64(std::vector<std::uint8_t>& out, std::uint64_t v);

// 恒定时间字节比较，避免签名/Nonce 比对引入侧信道。
bool constantTimeEqual(ByteView a, ByteView b) noexcept;

// ---------------------------------------------------------------------------
// IPv6 地址
// ---------------------------------------------------------------------------

using Ipv6Address = std::array<std::uint8_t, 16>;

// 解析 RFC 5952 风格 IPv6 文本 (支持 "::" 压缩与内嵌 IPv4)。失败返回 false。
bool parseIpv6Address(const std::string& text, Ipv6Address& out);
std::string ipv6ToString(const Ipv6Address& addr);

// ---------------------------------------------------------------------------
// 协议常量 (RFC 3971 / RFC 3972 / RFC 4861)
// ---------------------------------------------------------------------------

namespace opt_type {
constexpr std::uint8_t CGA = 11;            // RFC 3971 §5.4.1
constexpr std::uint8_t RSA_SIGNATURE = 12;  // RFC 3971 §5.4.2
constexpr std::uint8_t TIMESTAMP = 13;       // RFC 3971 §5.3.1
constexpr std::uint8_t NONCE = 14;          // RFC 3971 §5.3.2
}  // namespace opt_type

namespace icmp_type {
constexpr std::uint8_t ROUTER_SOLICITATION = 133;
constexpr std::uint8_t ROUTER_ADVERTISEMENT = 134;
constexpr std::uint8_t NEIGHBOR_SOLICITATION = 135;
constexpr std::uint8_t NEIGHBOR_ADVERTISEMENT = 136;
constexpr std::uint8_t REDIRECT = 137;
}  // namespace icmp_type

// RFC 3971 §5.4.2 规定的 128-bit CGA Message Type tag (SEND)。
inline constexpr Ipv6Address SEND_CGA_MESSAGE_TAG = {
    0x08, 0x6F, 0xCA, 0x5E, 0x10, 0xB2, 0x00, 0xC9,
    0x9C, 0x8C, 0xE0, 0x01, 0x64, 0x27, 0x7C, 0x08};

// Timestamp 选项以 64 位定点数承载：高 48 位为 Unix 秒，低 16 位为
// 1/65536 秒的小数部分；因此原始 u64 值本身就是以 1/65536 秒为单位的
// "tick"，状态机的 TS/RD 统一使用该刻度。
constexpr std::uint64_t TS_TICKS_PER_SECOND = 1ULL << 16;

std::uint64_t tsTicksFromParts(std::uint64_t wholeSeconds, std::uint16_t fraction16) noexcept;
std::uint64_t secondsToTsTicks(std::uint64_t seconds) noexcept;

// CGA 接口标识中被忽略的 5 个比特：最高 3 位 Sec 与第 7/8 位 u/g。
// 以 64 位大端整数表示 IID 时的掩码。
constexpr std::uint64_t CGA_IGNORED_IID_MASK = 0xE300000000000000ULL;
constexpr std::uint8_t CGA_SEC_MASK_BYTE = 0xE0;   // IID 首字节高 3 位
constexpr std::uint8_t CGA_UG_MASK_BYTE = 0x03;    // IID 首字节低 2 位 (u,g)

// RFC 3971 §10.2 推荐默认值 (换算为 timestamp tick)。
constexpr std::uint64_t DEFAULT_TIMESTAMP_DELTA_TICKS = 300ULL * TS_TICKS_PER_SECOND;  // 300 s
constexpr std::uint64_t DEFAULT_TIMESTAMP_FUZZ_TICKS = 1ULL * TS_TICKS_PER_SECOND;    // 1 s
constexpr std::uint32_t DEFAULT_TIMESTAMP_DRIFT_PPM = 10000;  // Drift = 0.01 (1%)，百万分比

// ---------------------------------------------------------------------------
// 结果与错误码
// ---------------------------------------------------------------------------

enum class Error : int {
    Ok = 0,
    TruncatedPacket,          // 报文/选项长度不足
    BadOptionLength,          // 选项 Length 为 0 或越界
    UnsupportedMessageType,   // 非 NS/NA/RA/RS/Redirect
    DuplicateOption,          // 同一 SEND 选项出现多次
    MissingCgaOption,
    MissingSignatureOption,
    MissingTimestampOption,
    MissingNonceOption,
    BadCgaOption,             // CGA 选项布局/Padding/DER 边界非法
    CollisionCountTooHigh,    // Collision Count > 2
    PrefixMismatch,           // CGA Subnet Prefix 与源地址高 64 位不一致
    Hash1Mismatch,            // 重建 Hash1 与 IID 在 Sec/u/g 之外不一致
    SecDowngrade,             // Sec 低于策略下限
    Hash2ProofInvalid,        // Hash2 前导零位数不足 16*Sec
    HashDigestTooShort,       // 注入哈希返回的摘要长度不足
    HashCallbackMissing,
    HashCallbackFailed,
    KeyHashMismatch,          // RSA 选项 Key Hash 与 CGA 公钥哈希不一致
    SignatureCallbackMissing,
    SignatureInvalid,         // 注入验签回调判定签名无效
    SignatureCallbackFailed,
    BadTimestampOption,
    TimestampStale,           // 新邻居：|RD-TS| 超出 Delta 窗口
    TimestampReplay,          // 已知邻居：TSnew <= TSlast (单调回退/重放)
    ArrivalRollback,          // RDnew < RDlast (到达时刻回退)
    TimestampDrift,           // 漂移/模糊不等式不成立
    BadNonceOption,
    NonceMismatch,            // Nonce 与 Solicitation 期望不一致
    OptionOrderViolation,     // 严格顺序策略下 SEND 选项次序非法
    InvalidArgument,
    CallbackException,
    InternalError,
};

const char* errorName(Error code) noexcept;

struct Result {
    Error code = Error::Ok;
    std::string detail;

    bool ok() const noexcept { return code == Error::Ok; }
    explicit operator bool() const noexcept { return ok(); }

    static Result success();
    static Result failure(Error code, std::string detail = {});
};

// ---------------------------------------------------------------------------
// 注入式密码学回调 (库本身不含任何密码学实现)
// ---------------------------------------------------------------------------

// 哈希回调：返回完整摘要；返回空向量表示失败。
// 生产环境可注入 SHA-1 (RFC 3971/3972 原生) 或敏捷哈希 (RFC 8928 等)。
using HashFunction = std::function<std::vector<std::uint8_t>(ByteView data)>;

// 验签回调：public_key 为 CGA 选项中的公钥字段 (DER 呈现)，
// signature 为 RSA Signature 选项中的签名字段 (已去除选项填充)，
// signed_data 为 buildSignedOctets() 规范化的签名字节串。
// 返回 true 表示验签通过。
using SignatureVerifyFunction =
    std::function<bool(ByteView public_key, ByteView signature, ByteView signed_data)>;

// 可选：根据公钥返回签名的固定长度 (例如 RSA-2048 -> 256)。
// 提供时库会从签名选项中切出精确签名字段并校验尾部填充为零；
// 不提供时把 Key Hash 之后的全部字节作为签名交给验签回调。
using SignatureLengthFunction = std::function<std::size_t(ByteView public_key)>;

struct CryptoCallbacks {
    HashFunction hash;
    SignatureVerifyFunction verify_signature;
    SignatureLengthFunction signature_length;

    bool hasHash() const { return static_cast<bool>(hash); }
    bool hasVerifier() const { return static_cast<bool>(verify_signature); }
};

// ---------------------------------------------------------------------------
// 策略配置
// ---------------------------------------------------------------------------

struct CgaPolicy {
    std::uint8_t max_collision_count = 2;  // RFC 3972: 仅允许 0/1/2
    std::uint8_t min_sec = 0;              // 策略 Sec 下限，用于拒绝降级攻击
    bool verify_hash2 = true;              // Sec>0 时校验 16*Sec 前导零
};

struct TimestampPolicy {
    // 所有时间量均使用 TS 定点 tick (1/65536 秒)。
    std::uint64_t delta_ticks = DEFAULT_TIMESTAMP_DELTA_TICKS;
    std::uint64_t fuzz_ticks = DEFAULT_TIMESTAMP_FUZZ_TICKS;
    std::uint32_t drift_ppm = DEFAULT_TIMESTAMP_DRIFT_PPM;  // 0..1_000_000
    // RFC 3971 §5.3.4.2 的漂移不等式之外，额外强制 TSnew > TSlast。
    // 这是针对"精确重放/时间戳回退"的严格单调守卫；置 false 可退回
    // RFC 原文的宽松语义 (相等时间戳只要漂移不等式成立即可处理，
    // 但状态仅在 TS 前进时更新)。
    bool strict_monotonic_ts = true;
};

struct SendPolicy {
    CgaPolicy cga;
    TimestampPolicy timestamp;

    // 网关关心的报文类型；默认仅 NS(135)/NA(136)/RA(134)。
    std::vector<std::uint8_t> allowed_icmp_types = {
        icmp_type::NEIGHBOR_SOLICITATION,
        icmp_type::NEIGHBOR_ADVERTISEMENT,
        icmp_type::ROUTER_ADVERTISEMENT};

    bool require_cga = true;
    bool require_rsa_signature = true;
    bool require_timestamp = true;
    // true 时所有报文都必须携带 Nonce (请求型场景通常由 expected_nonce/tracker 驱动)。
    bool require_nonce_option = false;

    // Nonce 选项出现时的最小熵长度 (RFC 建议至少 64 bit)。
    std::uint8_t min_nonce_bytes = 8;
    bool verify_key_hash = true;
    // 提供 signature_length 回调时，要求签名选项尾部填充字节全零。
    bool check_signature_padding = true;
    // true 时强制 draft-ietf-send-ndopt 的推荐次序：
    // CGA -> Nonce -> Timestamp -> RSA Signature，且签名选项必须在最后。
    bool enforce_option_order = false;
};

// ---------------------------------------------------------------------------
// 解析后的选项结构 (所有 ByteView 均指向输入报文，报文生命周期需覆盖使用期)
// ---------------------------------------------------------------------------

struct CgaOption {
    ByteView raw;                  // 整个选项 (Type..Length*8)
    std::size_t option_offset = 0; // 在 ICMPv6 报文中的偏移
    std::uint8_t length_units = 0; // Length 字段 (8 字节单位)
    std::uint8_t pad_length = 0;   // Pad Length 字段
    std::uint8_t reserved = 0;

    ByteView modifier;             // 128 bit
    ByteView subnet_prefix;        // 64 bit
    std::uint8_t collision_count = 0;

    ByteView public_key;           // DER 公钥 TLV (按 DER 长度自界定切分)
    ByteView extensions;           // 公钥之后、填充之前的扩展字段
    ByteView cga_parameters;       // Modifier‖Prefix‖CC‖Key‖Ext (Hash1/Hash2 输入)
    ByteView padding;              // 尾部填充
    bool key_boundary_der_ok = true;
};

struct RsaSignatureOption {
    ByteView raw;
    std::size_t option_offset = 0;
    std::uint8_t length_units = 0;
    std::uint16_t reserved = 0;
    ByteView key_hash;             // 128 bit Key Hash (公钥 SHA-1 最左 16 字节)
    ByteView signature_field;      // Key Hash 之后到选项末尾 (签名 + 填充)
};

struct TimestampOption {
    ByteView raw;
    std::size_t option_offset = 0;
    std::uint8_t length_units = 0;
    std::uint16_t reserved = 0;
    std::uint64_t raw_value = 0;   // 线上 64 位定点值
    std::uint64_t whole_seconds = 0;  // 高 48 位
    std::uint16_t fraction16 = 0;     // 低 16 位
    std::uint64_t ticks = 0;          // == raw_value，单位 1/65536 s
};

struct NonceOption {
    ByteView raw;
    std::size_t option_offset = 0;
    std::uint8_t length_units = 0;
    ByteView nonce;
};

struct OptionRecord {
    std::uint8_t type = 0;
    std::uint8_t length_units = 0;
    std::size_t offset = 0;
    std::size_t total_bytes = 0;
};

struct ParsedOptions {
    std::vector<OptionRecord> records;
    std::vector<CgaOption> cga;
    std::vector<RsaSignatureOption> rsa_signature;
    std::vector<TimestampOption> timestamp;
    std::vector<NonceOption> nonce;
    std::size_t options_start = 0;
    std::size_t options_end = 0;
};

struct ParsedNdMessage {
    ByteView packet;
    std::uint8_t icmp_type = 0;
    std::uint8_t icmp_code = 0;
    std::uint16_t icmp_checksum = 0;

    std::size_t ndp_header_start = 4;  // ICMP Type/Code/Checksum 之后
    std::size_t options_start = 0;
    ByteView ndp_header;               // [4, options_start)

    // NS/NA: 偏移 8 处的 Target Address；RA: 无 Target。
    bool has_target = false;
    Ipv6Address target{};
    std::uint8_t message_flags = 0;    // NA: R/S/O 标志字节 (偏移 4)；RA: Cur Hop Limit(偏移4)/Flags(偏移5)
    std::uint8_t ra_flags = 0;         // RA 偏移 5 的 M/O/H/Prf 标志
    std::uint8_t na_flags = 0;         // NA 偏移 4 的 R/S/O 标志

    ParsedOptions options;
};

// 解析完整 ICMPv6 ND 报文 (从 ICMPv6 Type 字段开始)。
// 只做结构性解析与长度校验；密码学与策略校验由后续函数/SendValidator 完成。
Result parseNdMessage(ByteView packet, ParsedNdMessage& out);

// ---------------------------------------------------------------------------
// 选项编码 (供报文构造、测试与集成方使用；全部输出 8 字节对齐)
// ---------------------------------------------------------------------------

// 构造 CGA 选项。public_key 应为 CGA Parameters 中承载的 DER 呈现；
// extensions 可选。自动计算 Length 与 Pad Length 并补零填充。
std::vector<std::uint8_t> encodeCgaOption(ByteView modifier16, ByteView subnetPrefix8,
                                           std::uint8_t collisionCount, ByteView publicKey,
                                           ByteView extensions = {});

std::vector<std::uint8_t> encodeTimestampOption(std::uint64_t tsTicks);
std::vector<std::uint8_t> encodeNonceOption(ByteView nonce);

// 构造 RSA Signature 选项：keyHash 必须为 16 字节；signature 为裸签名；
// 尾部按 8 字节对齐补零 (即 RFC 选项中的 Padding)。
std::vector<std::uint8_t> encodeRsaSignatureOption(ByteView keyHash16, ByteView signature);

// 用注入哈希计算公钥 Key Hash (最左 16 字节) 并编码完整签名选项。
std::vector<std::uint8_t> encodeRsaSignatureOption(const CryptoCallbacks& crypto,
                                                  ByteView publicKey, ByteView signature);

// 计算 RFC 4443/RFC 2460 的 ICMPv6 校验和 (调用前校验和字段应置 0)。
std::uint16_t icmpv6Checksum(const Ipv6Address& source, const Ipv6Address& destination,
                             ByteView icmpMessage);

// ---------------------------------------------------------------------------
// RFC 3972 CGA 核验
// ---------------------------------------------------------------------------

struct CgaVerificationInfo {
    std::uint8_t sec = 0;
    std::uint8_t collision_count = 0;
    std::uint64_t hash1_integer = 0;   // Hash1 最左 64 位 (大端整数)
    std::uint64_t iid_integer = 0;     // 源地址低 64 位 (大端整数)
    std::vector<std::uint8_t> hash2_prefix;  // Hash2 最左 112 位
    unsigned leading_zero_bits_hash2 = 0;
};

// 统计字节串开头的连续零比特数 (最多 8*size)。
unsigned countLeadingZeroBits(ByteView data) noexcept;

// 构造 RFC 3972 Hash2 输入：Modifier ‖ 8 个零 (替代 Subnet Prefix) ‖
// Collision Count ‖ Public Key ‖ Extensions。
std::vector<std::uint8_t> buildHash2Input(const CgaOption& cga);
std::vector<std::uint8_t> buildHash2Input(ByteView modifier16, std::uint8_t collisionCount,
                                           ByteView publicKey, ByteView extensions);

// 执行 RFC 3972 全部核验步骤并叠加策略下限。
// source 为报文 IPv6 源地址 (即待核验 CGA)。
Result verifyCgaAddress(const Ipv6Address& source, const CgaOption& cga, const CgaPolicy& policy,
                        const HashFunction& hash, CgaVerificationInfo* info = nullptr);

// ---------------------------------------------------------------------------
// RFC 3971 规范化签名数据
// ---------------------------------------------------------------------------

// 按 RFC 3971 §5.4.2 Digital Signature 规定的顺序拼装待签名八元组：
//   TAG(16) ‖ SourceAddr(16) ‖ DestAddr(16) ‖
//   ICMP Type(1) ‖ Code(1) ‖ Checksum(2) ‖
//   NDP 报文头 (Checksum 之后到选项之前) ‖
//   RSA Signature 选项之前的全部 NDP 选项原始字节。
// 签名选项本身及其后选项不包含在内 (与 RFC "preceding ... Signature option" 一致)。
std::vector<std::uint8_t> buildSignedOctets(const ParsedNdMessage& message,
                                             const Ipv6Address& source,
                                             const Ipv6Address& destination);

std::vector<std::uint8_t> buildSignedOctets(
    ByteView tag, const Ipv6Address& source, const Ipv6Address& destination,
    std::uint8_t icmpType, std::uint8_t icmpCode, std::uint16_t icmpChecksum,
    ByteView ndpHeader, ByteView optionsBeforeSignature);

// 在已解析报文中定位 RSA Signature 选项之前的选项区间。
// 找不到签名选项时返回空区间 (由调用方先做存在性检查)。
ByteView optionsBeforeSignature(const ParsedNdMessage& message);

// ---------------------------------------------------------------------------
// RFC 3971 §5.3.4 时间戳防重放状态机
// ---------------------------------------------------------------------------

struct PeerTiming {
    bool initialized = false;
    std::uint64_t ts_last = 0;  // TSlast：上次已接受报文的时间戳 tick
    std::uint64_t rd_last = 0;  // RDlast：上次已接受报文的到达时刻 tick
};

enum class TimestampVerdict {
    NewPeerFresh,           // 新邻居且 -Delta < RD-TS < +Delta
    KnownPeerAccepted,      // 已知邻居，漂移/模糊不等式成立
    NewPeerOutsideDelta,    // 新邻居时间戳超出 Delta 窗口
    ArrivalRollback,        // RDnew < RDlast
    TimestampRollback,      // 严格单调守卫：TSnew <= TSlast
    DriftFuzzFailed,        // TSnew+fuzz <= TSlast+(RDnew-RDlast)*(1-drift)-fuzz
};

struct TimestampCheckResult {
    TimestampVerdict verdict = TimestampVerdict::NewPeerFresh;
    std::int64_t rd_minus_ts = 0;       // 新邻居窗口诊断
    std::uint64_t expected_ts_advance = 0;  // dRD*(1-drift) 取整
    std::uint64_t boundary_lhs = 0;     // 不等式左值
    std::uint64_t boundary_rhs = 0;     // 不等式右值 (可能下溢时以 0 表示)
};

class TimestampReplayGuard {
public:
    explicit TimestampReplayGuard(TimestampPolicy policy = {});

    const TimestampPolicy& policy() const noexcept { return policy_; }

    // 纯检查，不修改状态。tsNewTicks 为报文 Timestamp 原值；
    // rdNewTicks 为集成方提供的到达时刻 (同一 tick 刻度)。
    TimestampCheckResult check(const Ipv6Address& peer, std::uint64_t tsNewTicks,
                               std::uint64_t rdNewTicks) const;

    // 全部校验通过后提交状态。遵循 RFC：仅当 TSnew > TSlast 时才更新
    // TSlast/RDlast (新邻居直接建立)。
    void commit(const Ipv6Address& peer, std::uint64_t tsNewTicks, std::uint64_t rdNewTicks);

    const PeerTiming* state(const Ipv6Address& peer) const;
    void clear(const Ipv6Address& peer);
    void reset();
    std::size_t peerCount() const;

private:
    TimestampPolicy policy_;
    std::map<Ipv6Address, PeerTiming> peers_;
};

// ---------------------------------------------------------------------------
// 一次性 Nonce 跟踪 (请求/应答配对)
// ---------------------------------------------------------------------------

class NonceTracker {
public:
    // 记录本端发出的 Solicitation 所携带的 Nonce，键通常为对端源地址。
    void expect(const Ipv6Address& key, ByteView nonce);
    bool matches(const Ipv6Address& key, ByteView nonce) const;
    // 匹配则移除并返回 true (Nonce 用后即焚)；不匹配保留待匹配项。
    bool consume(const Ipv6Address& key, ByteView nonce);
    void clear(const Ipv6Address& key);
    void reset();
    std::size_t pendingCount() const;

private:
    std::map<Ipv6Address, std::vector<std::uint8_t>> pending_;
};

// ---------------------------------------------------------------------------
// 一站式校验器
// ---------------------------------------------------------------------------

struct VerifyInput {
    ByteView packet;                       // 完整 ICMPv6 ND 报文
    Ipv6Address source{};                  // IPv6 源地址 (CGA)
    Ipv6Address destination{};              // IPv6 目的地址
    std::uint64_t arrival_ticks = 0;       // RDnew，TS tick 刻度

    // 若提供非空 expected_nonce，报文 Nonce 必须与其逐字节相等。
    ByteView expected_nonce;

    // 可选的请求型 Nonce 状态表；配置后，携带 Nonce 的报文必须命中
    // 以 source 为键的待匹配项，匹配成功后消费 (因此为非 const 指针)。
    NonceTracker* nonces = nullptr;
};

struct Verdict {
    Result result;
    ParsedNdMessage message;               // 视图指向输入报文
    bool cga_valid = false;
    std::uint8_t sec = 0;
    bool key_hash_valid = false;
    bool signature_valid = false;
    bool nonce_ok = true;
    TimestampCheckResult timing;
    bool timing_accepted = false;
    std::vector<std::uint8_t> signed_octets;  // 诊断/日志用规范化签名串
};

class SendValidator {
public:
    SendValidator(CryptoCallbacks crypto, SendPolicy policy = {});

    const CryptoCallbacks& crypto() const noexcept { return crypto_; }
    const SendPolicy& policy() const noexcept { return policy_; }
    TimestampReplayGuard& timing() noexcept { return timing_; }
    const TimestampReplayGuard& timing() const noexcept { return timing_; }

    // 执行完整流水线：解析 -> 选项存在性/顺序 -> CGA 核验 (含 Sec 下限)
    // -> Key Hash 绑定 -> 规范化签名验签 -> Nonce 配对 -> 时间戳防重放；
    // 仅在全部通过后提交时间戳状态。
    Verdict verify(const VerifyInput& input);

    // 分阶段接口 (便于集成方复用或单独测试)。
    Result parsePacket(ByteView packet, ParsedNdMessage& out) const;
    Result checkCga(const ParsedNdMessage& message, const Ipv6Address& source,
                    CgaVerificationInfo* info = nullptr) const;
    Result checkKeyHash(const CgaOption& cga, const RsaSignatureOption& sig) const;
    Result checkSignature(const ParsedNdMessage& message, const Ipv6Address& source,
                          const Ipv6Address& destination, bool& valid) const;
    Result checkTiming(const ParsedNdMessage& message, const Ipv6Address& source,
                       std::uint64_t arrivalTicks, TimestampCheckResult* out = nullptr) const;
    Result checkNonce(const ParsedNdMessage& message, const Ipv6Address& source,
                      ByteView expected, const NonceTracker* tracker, bool& ok) const;

private:
    CryptoCallbacks crypto_;
    SendPolicy policy_;
    TimestampReplayGuard timing_;
};

}  // namespace send

#endif  // SEND_CGA_SEND_HPP
