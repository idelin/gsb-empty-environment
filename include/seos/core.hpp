#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace seos {

using Bytes = std::vector<std::uint8_t>;

enum class Status : int {
    Ok = 0,
    InvalidArgument,       // 调用方传入的长度/参数不合法
    MalformedPayload,      // 二进制帧截断、魔数/版本/长度错误
    ReflectionRejected,    // Rnd.IFD 被原样反射为 Rnd.ICC
    CrossAdfRejected,      // ADF OID 与当前会话上下文不一致
    AuthenticationFailed,  // 双向响应/标签常量时间校验失败
    NotAuthenticated,      // 双向认证完成前访问受保护资源
    HandshakeNotStarted,   // 缺少读卡器挑战上下文
    SscRollback,           // 收到的 SSC 小于已接受的最大 SSC
    ReplayDetected,        // 收到重复 SSC / 重放旧安全报文
    MacInvalid,            // AES-128-CMAC 完整性校验失败
    PaddingInvalid,        // ISO/IEC 7816-4 填充或密文块形状错误
    SecureRejected         // 入站统一拒绝（MAC/解密/填充/帧错误不可区分）
};

const char* statusName(Status status);

Bytes hexDecode(const std::string& hex);
std::string hexEncode(const Bytes& data);
std::string hexEncode(const std::uint8_t* data, std::size_t length);

void appendBe16(Bytes& out, std::uint16_t value);
void appendBe32(Bytes& out, std::uint32_t value);
void appendBe64(Bytes& out, std::uint64_t value);
Bytes be64Bytes(std::uint64_t value);

std::uint16_t getBe16(const std::uint8_t* p);
std::uint32_t getBe32(const std::uint8_t* p);
std::uint64_t getBe64(const std::uint8_t* p);

Bytes concatBytes(std::initializer_list<Bytes> parts);
Bytes sliceBytes(const Bytes& data, std::size_t offset, std::size_t length);
Bytes randomBytes(std::size_t length);

// 常量时间比较：长度不同直接返回 false（长度在协议中均为固定公开宽度），
// 内容比较按位累积差异，不产生基于字节值的提前退出。
bool constantTimeEqual(const std::uint8_t* a, std::size_t aSize,
                       const std::uint8_t* b, std::size_t bSize);
bool constantTimeEqual(const Bytes& a, const Bytes& b);

// 用 volatile 写清零敏感缓冲，避免被编译器优化掉。
void secureWipe(void* data, std::size_t length);
void secureWipe(Bytes& data);

template <typename T>
class Result {
public:
    Result() = default;

    static Result ok(T value) { return Result(Status::Ok, std::move(value)); }
    static Result reject(Status status) { return Result(status, T{}); }

    bool ok() const { return status_ == Status::Ok; }
    Status status() const { return status_; }

    T& value() { return value_; }
    const T& value() const { return value_; }
    T& operator*() { return value_; }
    const T& operator*() const { return value_; }
    T* operator->() { return &value_; }
    const T* operator->() const { return &value_; }

private:
    Result(Status status, T value) : status_(status), value_(std::move(value)) {}

    Status status_ = Status::Ok;
    T value_{};
};

}  // namespace seos
