#include "gsb/yubi_otp/error.hpp"

namespace gsb::yubi {

const char* error_name(Error error) noexcept {
  switch (error) {
    case Error::Ok:                  return "OK";
    case Error::InvalidOtpLength:    return "INVALID_OTP_LENGTH";
    case Error::InvalidModHexChar:    return "INVALID_MODHEX_CHAR";
    case Error::InvalidHex:          return "INVALID_HEX";
    case Error::InvalidArgument:     return "INVALID_ARGUMENT";
    case Error::UnknownPublicId:    return "UNKNOWN_PUBLIC_ID";
    case Error::UidMismatch:         return "UID_MISMATCH";
    case Error::CrcMismatch:         return "CRC_MISMATCH";
    case Error::CounterReplay:        return "COUNTER_REPLAY";
    case Error::CounterRollback:      return "COUNTER_ROLLBACK";
    case Error::StateStoreError:     return "STATE_STORE_ERROR";
    case Error::InternalError:       return "INTERNAL_ERROR";
  }
  return "UNKNOWN_ERROR";
}

const char* error_message(Error error) noexcept {
  switch (error) {
    case Error::Ok:
      return "核验通过";
    case Error::InvalidOtpLength:
      return "OTP 长度必须为 44 个字符（12 字符 Public ID + 32 字符密文）";
    case Error::InvalidModHexChar:
      return "OTP 含严格 ModHex 字母表 cbdefghijklnrtuv 之外的字符";
    case Error::InvalidHex:
      return "十六进制参数格式非法";
    case Error::InvalidArgument:
      return "API 参数长度或取值非法";
    case Error::UnknownPublicId:
      return "Public ID 未在本服务绑定任何令牌";
    case Error::UidMismatch:
      return "解密出的私有 UID 与绑定记录不一致，令牌可能被克隆或绑定错误";
    case Error::CrcMismatch:
      return "ISO/IEC 13239 CRC 剩余值不等于 0xF0B8，密文损坏或密钥不匹配";
    case Error::CounterReplay:
      return "(use_ctr, session_ctr) 元组与已接受状态完全相同，判定为重放";
    case Error::CounterRollback:
      return "(use_ctr, session_ctr) 元组字典序回退，判定为计数器回退/克隆";
    case Error::StateStoreError:
      return "令牌计数器持久化状态读取或写入失败，已拒绝本次核验";
    case Error::InternalError:
      return "库内部错误";
  }
  return "未知错误";
}

}  // namespace gsb::yubi
