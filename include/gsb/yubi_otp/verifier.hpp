#pragma once

#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>

#include "gsb/yubi_otp/error.hpp"
#include "gsb/yubi_otp/otp.hpp"
#include "gsb/yubi_otp/state_store.hpp"
#include "gsb/yubi_otp/types.hpp"

namespace gsb::yubi {

// 一枚令牌的注册/绑定信息：Public ID（OTP 前 6 字节明文）、
// 16 字节 AES-128 密钥、设备私有 6 字节 UID。
struct TokenBinding {
  PublicId public_id{};
  AesKey aes_key{};
  PrivateUid private_uid{};
};

// 单次核验的完整结果。error == Ok 时 accepted 为 true 且 otp/state_after 有效。
struct VerifyResult {
  Error error = Error::Ok;
  bool accepted = false;

  // 出错位置（ModHex 非法字符下标；长度错误时为实际长度），其余错误为 0。
  std::size_t error_offset = 0;

  PublicId public_id{};
  OtpPlaintext otp{};
  CounterState state_before{};
  CounterState state_after{};

  const char* error_name() const noexcept { return gsb::yubi::error_name(error); }
  const char* message() const noexcept { return gsb::yubi::error_message(error); }
};

// 离线 OTP 核验器：串联 ModHex 严格解码 -> 绑定查找 -> AES-128 解密 ->
// ISO/IEC 13239 CRC 剩余值校验 -> UID 比对 -> 计数器字典序严格递增状态机。
//
// 线程安全：verify() 内部加锁，可被堡垒机认证服务的多个工作线程共享。
class Verifier {
 public:
  // 默认使用进程内状态存储（重启后状态丢失，仅适合测试/短期进程）。
  Verifier();

  // 注入持久化状态存储（推荐 FileStateStore 或自研 KV/Flash 后端）。
  explicit Verifier(std::unique_ptr<IStateStore> state_store);

  ~Verifier();
  Verifier(const Verifier&) = delete;
  Verifier& operator=(const Verifier&) = delete;
  Verifier(Verifier&&) = delete;
  Verifier& operator=(Verifier&&) = delete;

  // 注册或更新令牌绑定。绑定信息由注册流程安全下发，库不负责密钥分发。
  Error bind(const TokenBinding& binding);
  bool unbind(const PublicId& public_id);
  bool has_binding(const PublicId& public_id) const;
  std::optional<TokenBinding> binding(const PublicId& public_id) const;
  std::size_t binding_count() const;

  // 核验一个 44 字符 ModHex OTP。任何非 Ok 结果都不会推进持久化计数器。
  VerifyResult verify(std::string_view otp_text);

  // 计数器策略纯函数：
  //   首次观测（prev.seen==false）一律建立基线；
  //   否则要求 (new_use, new_session) 按无符号字典序严格大于 prev。
  //   元组相等 -> CounterReplay；任一层倒退 -> CounterRollback。
  static Error evaluate_counter(const CounterState& previous, uint16_t use_ctr,
                               uint8_t session_ctr) noexcept;

  // 字典序比较：(a_use,a_session) < (b_use,b_session)。
  static bool tuple_less(uint16_t use_a, uint8_t session_a, uint16_t use_b,
                        uint8_t session_b) noexcept;

 private:
  std::map<PublicId, TokenBinding> bindings_;
  std::unique_ptr<IStateStore> store_;
  std::mutex mutex_;
};

}  // namespace gsb::yubi
