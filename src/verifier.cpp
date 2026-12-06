#include "gsb/yubi_otp/verifier.hpp"

#include <utility>

#include "gsb/yubi_otp/aes128.hpp"
#include "gsb/yubi_otp/crc16.hpp"
#include "gsb/yubi_otp/modhex.hpp"

namespace gsb::yubi {

Verifier::Verifier() : store_(std::make_unique<InMemoryStateStore>()) {}

Verifier::Verifier(std::unique_ptr<IStateStore> state_store)
    : store_(std::move(state_store)) {
  if (!store_) store_ = std::make_unique<InMemoryStateStore>();
}

Verifier::~Verifier() = default;

Error Verifier::bind(const TokenBinding& binding) {
  bindings_[binding.public_id] = binding;
  return Error::Ok;
}

bool Verifier::unbind(const PublicId& public_id) {
  return bindings_.erase(public_id) != 0;
}

bool Verifier::has_binding(const PublicId& public_id) const {
  return bindings_.find(public_id) != bindings_.end();
}

std::optional<TokenBinding> Verifier::binding(const PublicId& public_id) const {
  const auto it = bindings_.find(public_id);
  if (it == bindings_.end()) return std::nullopt;
  return it->second;
}

std::size_t Verifier::binding_count() const { return bindings_.size(); }

bool Verifier::tuple_less(uint16_t use_a, uint8_t session_a, uint16_t use_b,
                        uint8_t session_b) noexcept {
  if (use_a != use_b) return use_a < use_b;
  return session_a < session_b;
}

Error Verifier::evaluate_counter(const CounterState& previous, uint16_t use_ctr,
                               uint8_t session_ctr) noexcept {
  if (!previous.seen) return Error::Ok;  // 首次观测建立基线

  if (use_ctr < previous.use_ctr) return Error::CounterRollback;
  if (use_ctr > previous.use_ctr) return Error::Ok;

  // use_ctr 相同，比较会话层。
  if (session_ctr > previous.session_ctr) return Error::Ok;
  if (session_ctr == previous.session_ctr) return Error::CounterReplay;
  return Error::CounterRollback;
}

VerifyResult Verifier::verify(std::string_view otp_text) {
  std::lock_guard<std::mutex> lock(mutex_);

  VerifyResult result;

  // 1) 严格长度 + ModHex 字母表解码（44 字符 -> 22 字节）。
  DecodedOtp decoded{};
  std::size_t bad_index = 0;
  Error decode_error = modhex_decode_otp(otp_text, decoded, &bad_index);
  if (decode_error != Error::Ok) {
    result.error = decode_error;
    result.error_offset = bad_index;
    return result;
  }

  // 2) 分离前 6 字节 Public ID 与后 16 字节密文。
  PublicId public_id{};
  PlaintextBlock ciphertext{};
  for (std::size_t i = 0; i < kPublicIdBytes; ++i) public_id[i] = decoded[i];
  for (std::size_t i = 0; i < kPlaintextBytes; ++i)
    ciphertext[i] = decoded[kPublicIdBytes + i];
  result.public_id = public_id;

  // 3) 按 Public ID 查找绑定密钥与私有 UID。
  const auto binding_it = bindings_.find(public_id);
  if (binding_it == bindings_.end()) {
    result.error = Error::UnknownPublicId;
    return result;
  }
  const TokenBinding& binding = binding_it->second;

  // 4) 自行实现的 AES-128 解密。
  PlaintextBlock plaintext{};
  aes128_decrypt_block(binding.aes_key, ciphertext, plaintext);

  // 5) ISO/IEC 13239 CRC 剩余值必须等于 0xF0B8（同时认证密文完整性与密钥正确性）。
  if (!yubi_crc_residual_valid(plaintext)) {
    result.error = Error::CrcMismatch;
    return result;
  }

  // 6) 解析明文结构体并比对私有 UID。
  const OtpPlaintext fields = otp_parse_plaintext(plaintext);
  result.otp = fields;
  if (fields.uid != binding.private_uid) {
    result.error = Error::UidMismatch;
    return result;
  }

  // 7) 读取持久化计数器状态（存储损坏时 fail-closed，绝不放行）。
  CounterState previous{};
  Error store_error = store_->load(public_id, previous);
  if (store_error != Error::Ok) {
    result.error = Error::StateStoreError;
    result.state_before = previous;
    return result;
  }
  result.state_before = previous;

  // 8) 元组字典序严格递增策略。
  Error counter_error = evaluate_counter(previous, fields.use_ctr, fields.session_ctr);
  if (counter_error != Error::Ok) {
    result.error = counter_error;
    return result;  // 拒绝推进状态
  }

  // 9) 推进并持久化新状态；持久化失败同样拒绝本次核验。
  CounterState next{fields.use_ctr, fields.session_ctr, true};
  store_error = store_->persist(public_id, next);
  if (store_error != Error::Ok) {
    result.error = Error::StateStoreError;
    return result;
  }

  result.state_after = next;
  result.accepted = true;
  result.error = Error::Ok;
  return result;
}

}  // namespace gsb::yubi
