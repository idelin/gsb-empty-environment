// 嵌入示例：把 gsb::yubi 静态库接入堡垒机认证服务的最小流程。
// 实际部署中，绑定信息（Public ID / AES key / 私有 UID）来自注册库或配置中心，
// 计数器状态建议使用 FileStateStore 或实现 IStateStore 对接 KV/Flash。

#include <iostream>
#include <memory>

#include "gsb/yubi_otp/yubi_otp.hpp"

using namespace gsb::yubi;

namespace {

// 用库内的封包/加密工具构造一枚合法 OTP（真实令牌由硬件完成同样的运算）。
std::string make_demo_otp(const TokenBinding& binding, uint16_t use_ctr,
                          uint8_t session_ctr) {
  OtpPlaintext fields;
  fields.uid = binding.private_uid;
  fields.use_ctr = use_ctr;
  fields.session_ctr = session_ctr;
  store_le_u24(fields.timestamp_raw, 0x00A1B2u);
  fields.random = {0x12, 0x34};

  PlaintextBlock plaintext{};
  otp_seal_plaintext(fields, plaintext);
  PlaintextBlock ciphertext{};
  aes128_encrypt_block(binding.aes_key, plaintext, ciphertext);
  return modhex_encode(binding.public_id, ciphertext);
}

void print_result(const VerifyResult& result) {
  if (result.accepted) {
    std::cout << "  [接受] use_ctr=" << result.otp.use_ctr
              << " session_ctr=" << static_cast<unsigned>(result.otp.session_ctr)
              << " 持久化状态=(" << result.state_after.use_ctr << ','
              << static_cast<unsigned>(result.state_after.session_ctr) << ")\n";
  } else {
    std::cout << "  [拒绝] " << result.error_name() << " — " << result.message() << '\n';
  }
}

}  // namespace

int main() {
  TokenBinding binding;
  binding.public_id = {0x2D, 0x34, 0x4E, 0x83, 0x20, 0x4A};
  hex_decode_fixed("ecde18dbe76fbd0c33330f1c354871db", binding.aes_key);
  binding.private_uid = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06};

  // 状态写入当前目录下的 example_state/，删除该目录即可重置演示。
  auto store = std::make_unique<FileStateStore>("example_state");
  Verifier verifier(std::move(store));
  verifier.bind(binding);

  const std::string otp1 = make_demo_otp(binding, 1, 0);
  const std::string otp2 = make_demo_otp(binding, 1, 1);

  std::cout << "OTP#1 " << otp1 << '\n';
  print_result(verifier.verify(otp1));

  std::cout << "OTP#2 " << otp2 << '\n';
  print_result(verifier.verify(otp2));

  std::cout << "OTP#2 精确重放 " << otp2 << '\n';
  print_result(verifier.verify(otp2));

  std::cout << "OTP#1 旧令牌重放（计数器回退） " << otp1 << '\n';
  print_result(verifier.verify(otp1));

  return 0;
}
