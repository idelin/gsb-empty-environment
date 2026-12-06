#pragma once

#include <cstdint>

namespace gsb::yubi {

// 统一错误码。所有核验失败都返回明确、可枚举的错误，且失败时绝不推进计数器状态。
enum class Error : int {
  Ok = 0,

  // 输入格式类
  InvalidOtpLength,    // OTP 不是恰好 44 个字符
  InvalidModHexChar,   // 含严格 ModHex 字母表之外的字符
  InvalidHex,          // 十六进制密钥/UID 字符串非法
  InvalidArgument,     // API 参数长度/取值非法

  // 令牌绑定与密码学校验类
  UnknownPublicId,     // 前 6 字节 Public ID 未绑定任何令牌
  UidMismatch,         // 解密出的私有 UID 与绑定记录不一致
  CrcMismatch,         // ISO/IEC 13239 CRC 剩余值 != 0xF0B8（密文损坏/密钥错误）

  // 计数器状态机类
  CounterReplay,       // (use_ctr, session_ctr) 与已接受元组完全相同（重放）
  CounterRollback,     // 元组字典序回退（克隆/旧令牌重放导致计数器倒退）

  // 持久化类
  StateStoreError,     // 状态文件读写/校验失败（fail-closed）

  InternalError        // 不应发生的内部错误
};

// 错误码的稳定短名称，适合日志/运维告警与测试断言。
const char* error_name(Error error) noexcept;

// 面向人的中文错误描述。
const char* error_message(Error error) noexcept;

}  // namespace gsb::yubi
