// SPDX-License-Identifier: MIT
//
// hawk_auth.hpp — 纯 C++17、零外部依赖的 Hawk 服务端持有证明校验库。
//
// 实现内容:
//   * 自研 SHA-256 / HMAC-SHA256 / 标准 Base64 编解码;
//   * 严格解析 `Authorization: Hawk id="..", ts="..", nonce="..",
//     mac="..", [hash=".."], [ext=".."]` (拒绝重复属性、未闭合引号、
//     控制字符与非法语法);
//   * 按 Hawk 规范拼接 `hawk.1.header` 多行规范化串与可选
//     `hawk.1.payload` 负载摘要串 (绑定 Content-Type 主类型与请求体);
//   * 恒定时间 MAC / 摘要比对;
//   * 可配置时间窗内的 (id, ts, nonce) 防重放缓存 (线程安全);
//   * 客户端时间戳超窗时生成 `Hawk ts="<serverTs>", tsm="<..>"`
//     漂移校正 WWW-Authenticate 头 (tsm 为 hawk.1.ts 签名);
//   * 阻断 ext / uri 等规范化字段中的 CR/LF 换行注入。

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace hawk {

inline constexpr std::size_t SHA256_DIGEST_BYTES = 32;

using Sha256Digest = std::array<std::uint8_t, SHA256_DIGEST_BYTES>;

// ---------------------------------------------------------------------------
// 密码学原语 (全部为内置实现, 不依赖 OpenSSL 等外部库)
// ---------------------------------------------------------------------------

/// 计算 SHA-256 摘要。
Sha256Digest sha256(const std::uint8_t* data, std::size_t length);
Sha256Digest sha256(std::string_view data);

/// 计算 HMAC-SHA256。
Sha256Digest hmacSha256(const std::uint8_t* key, std::size_t keyLength,
                        const std::uint8_t* message, std::size_t messageLength);
Sha256Digest hmacSha256(std::string_view key, std::string_view message);

/// 标准 Base64 编码 (带 `=` 填充, 字母表 A-Za-z0-9+/)。
std::string base64Encode(const std::uint8_t* data, std::size_t length);
std::string base64Encode(const Sha256Digest& digest);

/// 严格 Base64 解码: 要求长度为 4 的倍数、填充位置正确、字符合法。
/// 失败返回 false 且 output 被清空。
bool base64Decode(std::string_view encoded, std::vector<std::uint8_t>& output);

/// 恒定时间字节比较 (长度由调用方保证一致; 不产生提前退出分支)。
bool constantTimeEqual(const std::uint8_t* lhs, const std::uint8_t* rhs,
                       std::size_t length);

// ---------------------------------------------------------------------------
// Hawk 协议数据模型与错误码
// ---------------------------------------------------------------------------

enum class HawkError : int {
    Ok = 0,
    NoAuthorizationHeader,        // 未提供 Authorization 头
    UnsupportedScheme,            // 不是 Hawk 认证方案
    MalformedHeader,              // 头字段语法错误
    DuplicateAttribute,           // 出现重复属性
    UnterminatedQuote,            // 引号未闭合
    IllegalControlCharacter,       // 属性值中出现控制字符
    MissingAttribute,             // 缺少 id/ts/nonce/mac 等必填字段
    InvalidTimestamp,             // ts 不是合法的十进制 Unix 秒
    InvalidBase64,                // mac/hash/tsm 不是合法 Base64
    UnknownClient,                // 凭据解析器找不到 id 对应的密钥
    NewlineInjection,             // 规范化字段含 CR/LF, 疑似多行串注入
    TimestampOutOfWindow,         // 客户端时间戳超出可配置时间窗
    ReplayDetected,               // (id, ts, nonce) 命中防重放缓存
    BadMac,                       // MAC 核验失败 (含长度不符)
    BadPayloadHash                // 负载摘要核验失败
};

/// 稳定的错误码名称 (便于日志 / 测试断言)。
const char* errorToString(HawkError error);

/// 从 Authorization 头解析出的 Hawk 属性 (均为原始字符串, 未做转义处理)。
struct HeaderFields {
    std::string id;
    std::string ts;
    std::string nonce;
    std::string hash;  // 可选: 负载摘要 (Base64)
    std::string ext;   // 可选: 扩展数据
    std::string mac;   // 必填: 规范化头的 HMAC-SHA256 (Base64)
};

/// 服务端重建规范化串所需的请求上下文。
struct RequestContext {
    std::string method;       // HTTP 方法, 如 "GET" / "POST" (按签名时原值)
    std::string uri;          // 请求目标 (path + query), 与客户端签名完全一致
    std::string host;          // Host 头中的主机名 (不含端口)
    std::string port;         // 端口十进制字符串, 如 "443" / "80"
    std::string contentType;   // 原始 Content-Type 头, 可含 "; charset=..."
    std::string_view body;     // 原始请求体字节 (不做解码/重编码)
};

/// 服务端持有的客户端凭据 (Hawk 对称密钥)。
struct Credential {
    std::string id;
    std::string key;
};

/// 凭据解析回调: 网关注入自己的账号/密钥存储查询逻辑。
using CredentialResolver =
    std::function<std::optional<Credential>(const std::string& id)>;

struct VerifierConfig {
    /// 时间戳漂移允许窗口 (秒), |now - ts| <= skew 视为合法; Hawk 默认 60。
    std::int64_t timestampSkewSec = 60;
    /// 防重放缓存中 (id, ts, nonce) 条目的保留时长 (秒)。
    std::int64_t replayTtlSec = 300;
};

struct VerifyResult {
    bool ok = false;
    HawkError error = HawkError::Ok;
    std::string detail;              // 人类可读的失败原因 (英文, 便于日志)
    HeaderFields fields;             // 解析成功后的头属性

    // 仅在 error == TimestampOutOfWindow 时填充:
    std::string wwwAuthenticate;     // 完整 WWW-Authenticate 头值
    std::string serverTimestamp;     // 服务端当前 Unix 秒 (ts)
    std::string timestampMac;        // hawk.1.ts 签名 (tsm, Base64)
};

// ---------------------------------------------------------------------------
// 解析与规范化 (也可单独用于测试 / 嵌入式集成)
// ---------------------------------------------------------------------------

/// 严格解析 Authorization 头的 *值* (即 `Hawk ...` 部分, 不含 `Authorization:`
/// 前缀)。失败返回 false 并设置 error/detail; 成功时 out 被填充。
bool parseAuthorizationHeader(std::string_view headerValue, HeaderFields& out,
                              HawkError& error, std::string& detail);

/// 提取 Content-Type 的主类型: 取 ';' 之前部分, 去除首尾 OWS 并转小写,
/// 例如 "Application/JSON; charset=UTF-8" -> "application/json"。
/// 空输入返回空串 (对应 hawk.1.payload 的空 Content-Type 行)。
std::string mainContentType(std::string_view contentType);

/// 拼接 `hawk.1.payload\n<主类型>\n<请求体原始字节>` (末尾无换行)。
std::string buildPayloadNormalized(const RequestContext& request);

/// 拼接 `hawk.1.header` 九行规范化串 (每行以 '\n' 结尾, 含末尾换行)。
/// 若任一进入规范串的字段 (ts/nonce/method/uri/host/port/hash/ext) 含有
/// CR 或 LF, 返回 false 且 error = NewlineInjection, 防止多行串注入。
bool buildHeaderNormalized(const HeaderFields& fields,
                           const RequestContext& request,
                           std::string& normalized, HawkError& error);

/// 生成漂移校正头值: `Hawk ts="<serverTs>", tsm="<hmac(key,
/// "hawk.1.ts\n<serverTs>\n") 的 Base64>"`。
std::string buildTimestampChallenge(std::int64_t serverTimestampSec,
                                   std::string_view key);

/// 按 Hawk 线路格式序列化属性 (id, ts, nonce, mac, [hash], [ext])。
std::string formatAuthorizationHeader(const HeaderFields& fields);

// ---------------------------------------------------------------------------
// 线程安全的 (id, ts, nonce) 防重放缓存
// ---------------------------------------------------------------------------

class ReplayCache {
public:
    explicit ReplayCache(std::chrono::seconds ttl = std::chrono::seconds(300));
    explicit ReplayCache(std::int64_t ttlSeconds);

    /// 检查并登记三元组。首次出现 (或条目已过期) 返回 true;
    /// 窗口内重复出现返回 false (重放)。nowEpochSec 为可注入时钟。
    bool checkAndInsert(const std::string& id, const std::string& ts,
                        const std::string& nonce, std::int64_t nowEpochSec);

    /// 清理所有已过期条目。
    void prune(std::int64_t nowEpochSec);

    std::size_t size() const;
    void clear();

private:
    struct Entry {
        std::int64_t expiresAt;
    };

    static std::string makeKey(const std::string& id, const std::string& ts,
                               const std::string& nonce);
    void pruneLocked(std::int64_t nowEpochSec);

    mutable std::mutex mutex_;
    std::unordered_map<std::string, Entry> seen_;
    std::int64_t ttlSeconds_;
};

// ---------------------------------------------------------------------------
// 服务端校验器 (网关中间件直接持有)
// ---------------------------------------------------------------------------

class Verifier {
public:
    /// resolver: 按 id 返回服务端持有的凭据; config: 时间窗配置;
    /// cache: 可在多个 Verifier / 中间件实例间共享的防重放缓存,
    ///        传 nullptr 时创建独立缓存。
    Verifier(CredentialResolver resolver,
             VerifierConfig config = VerifierConfig{},
             std::shared_ptr<ReplayCache> cache = nullptr);

    /// 使用系统时钟的校验入口。
    VerifyResult verify(std::string_view authorizationHeader,
                        const RequestContext& request) const;

    /// 使用注入时钟的校验入口 (单元测试 / 确定性重放)。
    VerifyResult verify(std::string_view authorizationHeader,
                        const RequestContext& request,
                        std::int64_t nowEpochSec) const;

    const VerifierConfig& config() const;
    std::shared_ptr<ReplayCache> replayCache() const;

private:
    CredentialResolver resolver_;
    VerifierConfig config_;
    std::shared_ptr<ReplayCache> cache_;
};

// ---------------------------------------------------------------------------
// 客户端签名辅助 (供单元测试与网关联调 / 嵌入式客户端使用)
// ---------------------------------------------------------------------------

struct SignOptions {
    std::int64_t timestampSec = 0;  // 0 表示取当前系统时间
    std::string nonce;              // 空则自动生成随机 nonce
    std::string ext;                // 可选 ext
    std::string hash;              // 显式提供的负载摘要 (Base64)
    bool computePayloadHash = false;  // 是否按 request 的 body/Content-Type 计算
};

struct SignResult {
    bool ok = false;
    HawkError error = HawkError::Ok;
    std::string detail;
    std::string header;             // 可直接放入 Authorization 头的值
    std::string normalized;         // 实际参与 MAC 的 hawk.1.header 串
    std::string payloadNormalized;  // 参与负载摘要的 hawk.1.payload 串
    std::string macBase64;
    std::string hashBase64;
    std::string nonce;
    std::int64_t timestampSec = 0;
};

/// 按 Hawk 规范完成负载摘要 (可选) 与头 MAC 签名并序列化 Authorization 头。
/// 规范化字段含换行注入时返回 ok=false / NewlineInjection。
SignResult signRequest(const Credential& credential,
                       const RequestContext& request,
                       const SignOptions& options);

/// 生成随机 nonce (randomBytes 个随机字节的标准 Base64)。
std::string generateNonce(std::size_t randomBytes = 12);

/// 当前 Unix 秒 (系统时钟)。
std::int64_t currentEpochSeconds();

}  // namespace hawk
