// ykotp —— gsb::yubi 库的命令行演示/运维工具。
//
//   ykotp parse  <AES_KEY_HEX_32> <OTP_44>
//       仅解密并打印 OTP 明文与 CRC 校验结果（对标 yubico-c 的 ykparse）。
//   ykotp verify <BINDINGS_FILE> <STATE_DIR> <OTP_44>
//       加载绑定文件并执行完整核验（含持久化计数器状态机）。
//       绑定文件每行: <PUBLIC_ID_MODHEX_12 或 HEX_12> <AES_KEY_HEX_32> <UID_HEX_12>
//       以 # 开头或空行忽略。
//   ykotp gen    <AES_KEY_HEX_32> <UID_HEX_12> <PUBLIC_ID_MODHEX_12>
//                <USE_CTR> <SESSION_CTR> [TIMESTAMP_24] [RANDOM_HEX_4]
//       按线格式构造一枚合法 OTP（主要用于联调与测试）。

#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>
#include <algorithm>

#include "gsb/yubi_otp/yubi_otp.hpp"

using namespace gsb::yubi;

namespace {

void print_usage(std::ostream& out) {
  out <<
      "用法:\n"
      "  ykotp parse  <aes-key-hex-32> <otp-44>\n"
      "  ykotp verify <bindings-file> <state-dir> <otp-44>\n"
      "  ykotp gen    <aes-key-hex-32> <uid-hex-12> <public-id-modhex-12>\n"
      "               <use-ctr> <session-ctr> [timestamp-24] [random-hex-4]\n";
}

int cmd_parse(int argc, char** argv) {
  // 经 main 平移后 argv[0] 为子命令名，argv[1..2] 为 key/token。
  if (argc != 3) {
    print_usage(std::cerr);
    return 64;
  }
  AesKey key{};
  if (!hex_decode_fixed(std::string_view(argv[1]), key)) {
    std::cerr << "错误: AES 密钥必须是 32 个十六进制字符\n";
    return 64;
  }
  const std::string otp_text = argv[2];
  std::vector<uint8_t> raw;
  std::size_t bad_index = 0;
  const Error decode_error = modhex_decode(otp_text, raw, &bad_index);
  if (decode_error != Error::Ok) {
    std::cerr << "错误: OTP 含严格 ModHex 字母表 " << kModHexAlphabet
              << " 之外的字符，位置 " << bad_index << '\n';
    return 1;
  }

  // 标准线格式为 44 字符 -> 22 字节（6 字节 Public ID + 16 字节密文）；
  // 同时兼容 yubico-c 文档中 40 字符的可变长身份演示向量（4 字节身份 + 16 密文）。
  PublicId public_id{};
  PlaintextBlock ciphertext{};
  std::string pid_modhex;
  std::string pid_hex;
  if (raw.size() == kDecodedOtpBytes) {
    for (std::size_t i = 0; i < kPublicIdBytes; ++i) public_id[i] = raw[i];
    for (std::size_t i = 0; i < kPlaintextBytes; ++i)
      ciphertext[i] = raw[kPublicIdBytes + i];
    pid_modhex = modhex_encode(public_id);
    pid_hex = hex_encode(public_id);
  } else if (raw.size() == 4 + kPlaintextBytes) {
    for (std::size_t i = 0; i < kPlaintextBytes; ++i) ciphertext[i] = raw[4 + i];
    pid_modhex = modhex_encode(raw.data(), 4);
    pid_hex = hex_encode(raw.data(), 4);
  } else {
    std::cerr << "错误: OTP 解码为 " << raw.size()
              << " 字节；期望 22（44 字符标准 OTP）或 20（40 字符演示向量）\n";
    return 1;
  }

  PlaintextBlock plaintext{};
  aes128_decrypt_block(key, ciphertext, plaintext);
  const OtpPlaintext fields = otp_parse_plaintext(plaintext);
  const uint16_t residual = crc16_iso13239(plaintext);
  const bool crc_ok = residual == kIso13239CrcResidual;

  std::cout << "public_id_modhex : " << pid_modhex << '\n';
  std::cout << "public_id_hex    : " << pid_hex << '\n';
  std::cout << "plaintext_hex    : " << hex_encode(plaintext) << '\n';
  std::cout << "uid_hex          : " << hex_encode(fields.uid) << '\n';
  std::cout << "use_ctr          : " << fields.use_ctr << '\n';
  std::cout << "timestamp_8hz    : " << fields.timestamp_8hz()
            << " (raw " << hex_encode(std::array<uint8_t, 3>{
                   fields.timestamp_raw[0], fields.timestamp_raw[1],
                   fields.timestamp_raw[2]})
            << ")\n";
  std::cout << "session_ctr      : " << static_cast<unsigned>(fields.session_ctr) << '\n';
  std::cout << "random_hex       : " << hex_encode(fields.random) << '\n';
  std::cout << "crc_stored_le    : 0x" << std::hex << std::setw(4) << std::setfill('0')
            << fields.crc_stored << std::dec << '\n';
  std::cout << "crc_residual     : 0x" << std::hex << std::setw(4) << std::setfill('0')
            << residual << std::dec << " (期望 0xF0B8)\n";
  std::cout << "crc_check        : " << (crc_ok ? "PASS" : "FAIL") << '\n';
  return crc_ok ? 0 : 1;
}

bool parse_public_id_field(const std::string& text, PublicId& public_id) {
  if (text.size() == kPublicIdTextLength && is_modhex_char(text[0])) {
    // Public ID 本身是 12 个 ModHex 字符 = 6 字节，直接解码。
    std::vector<uint8_t> bytes;
    if (modhex_decode(text, bytes) == Error::Ok && bytes.size() == kPublicIdBytes) {
      std::copy(bytes.begin(), bytes.end(), public_id.begin());
      return true;
    }
  }
  return hex_decode_fixed(std::string_view(text), public_id);
}

int cmd_verify(int argc, char** argv) {
  // argv[1..3] = bindings-file / state-dir / otp。
  if (argc != 4) {
    print_usage(std::cerr);
    return 64;
  }
  const std::string bindings_path = argv[1];
  const std::string state_dir = argv[2];
  const std::string otp_text = argv[3];

  std::ifstream bindings_file(bindings_path);
  if (!bindings_file) {
    std::cerr << "错误: 无法打开绑定文件 " << bindings_path << '\n';
    return 64;
  }

  auto store = std::make_unique<FileStateStore>(state_dir);
  Verifier verifier(std::move(store));

  std::string line;
  std::size_t line_no = 0;
  std::size_t bound = 0;
  while (std::getline(bindings_file, line)) {
    ++line_no;
    const std::size_t first_non_space = line.find_first_not_of(" \t\r\n");
    if (first_non_space == std::string::npos) continue;
    const std::string trimmed = line.substr(first_non_space);
    if (trimmed[0] == '#') continue;

    std::istringstream iss(trimmed);
    std::string pid_field, key_field, uid_field;
    if (!(iss >> pid_field >> key_field >> uid_field)) {
      std::cerr << "错误: 绑定文件第 " << line_no << " 行字段不足\n";
      return 64;
    }
    TokenBinding binding;
    if (!parse_public_id_field(pid_field, binding.public_id)) {
      std::cerr << "错误: 第 " << line_no << " 行 Public ID 无法解析: " << pid_field << '\n';
      return 64;
    }
    if (!hex_decode_fixed(std::string_view(key_field), binding.aes_key)) {
      std::cerr << "错误: 第 " << line_no << " 行 AES 密钥必须为 32 位 hex\n";
      return 64;
    }
    if (!hex_decode_fixed(std::string_view(uid_field), binding.private_uid)) {
      std::cerr << "错误: 第 " << line_no << " 行 UID 必须为 12 位 hex\n";
      return 64;
    }
    verifier.bind(binding);
    ++bound;
  }

  if (bound == 0) {
    std::cerr << "错误: 绑定文件中没有有效令牌记录\n";
    return 64;
  }

  const VerifyResult result = verifier.verify(otp_text);
  if (result.accepted) {
    std::cout << "VERIFY OK public_id=" << modhex_encode(result.public_id)
              << " uid=" << hex_encode(result.otp.uid)
              << " use_ctr=" << result.otp.use_ctr
              << " session_ctr=" << static_cast<unsigned>(result.otp.session_ctr)
              << " state=(" << result.state_after.use_ctr << ','
              << static_cast<unsigned>(result.state_after.session_ctr) << ")\n";
    return 0;
  }
  std::cerr << "VERIFY REJECT " << result.error_name() << " (offset=" << result.error_offset
            << "): " << result.message() << '\n';
  return 2;
}

int cmd_gen(int argc, char** argv) {
  // argv[1..5] = key/uid/pid/use/session；argv[6]=可选 timestamp；argv[7]=可选 random。
  if (argc < 6 || argc > 8) {
    print_usage(std::cerr);
    return 64;
  }
  AesKey key{};
  PrivateUid uid{};
  PublicId public_id{};
  if (!hex_decode_fixed(std::string_view(argv[1]), key) ||
      !hex_decode_fixed(std::string_view(argv[2]), uid) ||
      !parse_public_id_field(argv[3], public_id)) {
    std::cerr << "错误: 密钥/UID/Public ID 参数格式非法\n";
    return 64;
  }
  const uint16_t use_ctr = static_cast<uint16_t>(std::stoul(argv[4], nullptr, 0));
  const uint8_t session_ctr = static_cast<uint8_t>(std::stoul(argv[5], nullptr, 0));
  uint32_t timestamp = 0x010203u;
  if (argc >= 7) timestamp = static_cast<uint32_t>(std::stoul(argv[6], nullptr, 0));
  std::array<uint8_t, kRandomBytes> random{0xA5, 0x5A};
  if (argc == 8) {
    std::vector<uint8_t> random_bytes;
    if (!hex_decode(std::string_view(argv[7]), random_bytes) || random_bytes.size() != 2) {
      std::cerr << "错误: random 必须为 4 个十六进制字符\n";
      return 64;
    }
    random = {random_bytes[0], random_bytes[1]};
  }

  OtpPlaintext fields;
  fields.uid = uid;
  fields.use_ctr = use_ctr;
  fields.session_ctr = session_ctr;
  store_le_u24(fields.timestamp_raw, timestamp);
  fields.random = random;

  PlaintextBlock plaintext{};
  otp_seal_plaintext(fields, plaintext);
  PlaintextBlock ciphertext{};
  aes128_encrypt_block(key, plaintext, ciphertext);
  std::cout << modhex_encode(public_id, ciphertext) << '\n';
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    print_usage(std::cout);
    return 64;
  }
  const std::string command = argv[1];
  if (command == "parse") return cmd_parse(argc - 1, argv + 1);
  if (command == "verify") return cmd_verify(argc - 1, argv + 1);
  if (command == "gen") return cmd_gen(argc - 1, argv + 1);
  if (command == "-h" || command == "--help" || command == "help") {
    print_usage(std::cout);
    return 0;
  }
  std::cerr << "未知子命令: " << command << '\n';
  print_usage(std::cerr);
  return 64;
}
