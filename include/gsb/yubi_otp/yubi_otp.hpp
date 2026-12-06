#pragma once

// gsb::yubi —— 纯 C++17、零第三方依赖的 YubiKey AES-128 OTP 离线核验静态库。
// 包含 ModHex 严格解码、自研 AES-128、ISO/IEC 13239 CRC-16 剩余值校验、
// OTP 明文结构解析、令牌绑定与 (use_ctr, session_ctr) 持久化防重放状态机。

#include "gsb/yubi_otp/aes128.hpp"
#include "gsb/yubi_otp/crc16.hpp"
#include "gsb/yubi_otp/error.hpp"
#include "gsb/yubi_otp/hex.hpp"
#include "gsb/yubi_otp/modhex.hpp"
#include "gsb/yubi_otp/otp.hpp"
#include "gsb/yubi_otp/state_store.hpp"
#include "gsb/yubi_otp/types.hpp"
#include "gsb/yubi_otp/verifier.hpp"
