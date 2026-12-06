// gsb::yubi 单元测试：零第三方测试框架，直接编译进可执行文件，由 ctest 运行。
// 覆盖：ModHex 严格字母表/长度、AES-128 标准向量、CRC-16/ISO13239 剩余值、
// 官方 ykparse 金标准向量、正常计数器推进、双层计数器重放、克隆回退、
// UID 不匹配、未知 Public ID、损坏密文拒绝且状态不推进、文件持久化/跨实例/损坏。

#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#if defined(__APPLE__) || defined(__linux__)
#include <unistd.h>
#endif

#include "gsb/yubi_otp/yubi_otp.hpp"

using namespace gsb::yubi;

namespace testfw {

int g_checks = 0;
int g_failures = 0;

struct Case {
  const char* name;
  void (*fn)();
};

std::vector<Case>& cases() {
  static std::vector<Case> registry;
  return registry;
}

struct Registrar {
  Registrar(const char* name, void (*fn)()) { cases().push_back({name, fn}); }
};

void report_failure(const char* expression, const char* file, int line) {
  ++g_failures;
  std::cout << "      [FAIL] " << expression << "  (" << file << ':' << line << ")\n";
}

}  // namespace testfw

#define CHECK(cond)                                                                 \
  do {                                                                              \
    ++testfw::g_checks;                                                             \
    if (!(cond)) testfw::report_failure(#cond, __FILE__, __LINE__);                \
  } while (false)

#define TEST_CASE(name)                                                             \
  static void name();                                                               \
  static testfw::Registrar registrar_##name(#name, name);                          \
  static void name()

namespace {

namespace fs = std::filesystem;

struct Fixture {
  PublicId pid{0x10, 0x20, 0x30, 0x40, 0x50, 0x60};
  AesKey key{};
  PrivateUid uid{0x01, 0x02, 0x03, 0x04, 0x05, 0x06};

  Fixture() { CHECK(hex_decode_fixed("00112233445566778899aabbccddeeff", key)); }

  TokenBinding binding() const { return TokenBinding{pid, key, uid}; }
};

// 按真实令牌流程构造一枚 44 字符 OTP：封包(含 CRC) -> AES-128 加密 -> ModHex。
std::string build_otp(const Fixture& fx, uint16_t use_ctr, uint8_t session_ctr,
                      uint32_t timestamp = 0x123456u,
                      std::array<uint8_t, kRandomBytes> random = {0xAA, 0xBB},
                      const PrivateUid* uid_override = nullptr,
                      bool corrupt_crc_field = false) {
  OtpPlaintext fields;
  fields.uid = (uid_override != nullptr) ? *uid_override : fx.uid;
  fields.use_ctr = use_ctr;
  fields.session_ctr = session_ctr;
  store_le_u24(fields.timestamp_raw, timestamp);
  fields.random = random;

  PlaintextBlock plaintext{};
  otp_seal_plaintext(fields, plaintext);
  if (corrupt_crc_field) plaintext[14] = static_cast<uint8_t>(plaintext[14] ^ 0xFFu);

  PlaintextBlock ciphertext{};
  aes128_encrypt_block(fx.key, plaintext, ciphertext);
  return modhex_encode(fx.pid, ciphertext);
}

char different_modhex_char(char current) {
  for (char candidate : kModHexAlphabet) {
    if (candidate != current) return candidate;
  }
  return 'c';
}

// 避免在 CHECK 宏参数中直接写带逗号的花括号初始化列表。
bool state_is(const CounterState& state, uint16_t use_ctr, uint8_t session_ctr) noexcept {
  return state.seen && state.use_ctr == use_ctr && state.session_ctr == session_ctr;
}

void split_otp(const std::string& otp_text, PublicId& public_id,
               PlaintextBlock& ciphertext) {
  DecodedOtp decoded{};
  CHECK(modhex_decode_otp(otp_text, decoded) == Error::Ok);
  for (std::size_t i = 0; i < kPublicIdBytes; ++i) public_id[i] = decoded[i];
  for (std::size_t i = 0; i < kPlaintextBytes; ++i)
    ciphertext[i] = decoded[kPublicIdBytes + i];
}

struct ScopedTempDir {
  fs::path path;

  explicit ScopedTempDir(const std::string& tag) {
    const char* env_root = std::getenv("GSB_YUBI_TEST_TMPDIR");
    if (env_root == nullptr || *env_root == '\0') env_root = std::getenv("TMPDIR");
    fs::path root = (env_root != nullptr && *env_root != '\0') ? fs::path(env_root)
                                                               : fs::current_path();
    std::string unique = tag + '_' + std::to_string(
#if defined(__APPLE__) || defined(__linux__)
        static_cast<unsigned long>(::getpid())
#else
        0UL
#endif
    );
    path = root / ("gsb_yubi_test_" + unique);
    std::error_code ec;
    fs::create_directories(path, ec);
    CHECK(!ec);
  }

  ~ScopedTempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }

  std::string str() const { return path.string(); }
};

}  // namespace

// ---------------------------------------------------------------------------
// ModHex 严格字母表与解码
// ---------------------------------------------------------------------------

TEST_CASE(test_modhex_alphabet_mapping) {
  CHECK(kModHexAlphabet.size() == 16);
  CHECK(std::string(kModHexAlphabet) == "cbdefghijklnrtuv");

  for (int nibble = 0; nibble < 16; ++nibble) {
    CHECK(modhex_char_value(kModHexAlphabet[static_cast<std::size_t>(nibble)]) ==
          static_cast<uint8_t>(nibble));
  }

  // 字母表自身两两解码: cb de fg hi jk ln rt uv -> 01 23 45 67 89 ab cd ef
  std::vector<uint8_t> bytes;
  CHECK(modhex_decode(kModHexAlphabet, bytes) == Error::Ok);
  const std::vector<uint8_t> expected{0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};
  CHECK(bytes == expected);
  CHECK(modhex_encode(bytes.data(), bytes.size()) == std::string(kModHexAlphabet));

  std::array<uint8_t, kDecodedOtpBytes> zeros{};
  CHECK(modhex_encode(zeros) == std::string(kOtpTextLength, 'c'));
}

TEST_CASE(test_modhex_strict_rejects_length_and_alphabet) {
  const Fixture fx;
  const std::string good = build_otp(fx, 1, 0);
  CHECK(good.size() == kOtpTextLength);

  DecodedOtp decoded{};
  std::size_t bad_index = 999;
  CHECK(modhex_decode_otp("", decoded, &bad_index) == Error::InvalidOtpLength);
  CHECK(bad_index == 0);
  CHECK(modhex_decode_otp(good.substr(0, 43), decoded, &bad_index) ==
        Error::InvalidOtpLength);
  CHECK(bad_index == 43);
  CHECK(modhex_decode_otp(good + "c", decoded, &bad_index) == Error::InvalidOtpLength);
  CHECK(bad_index == 45);  // 长度错误时 offset 报告实际字符数

  // 字母表之外的代表性字符：数字、未使用字母、大写、空白与符号。
  const char* bad_chars[] = {"a", "0", "9", "z", "m", "o", "p", "q", "s",
                             "w", "x", "y", "A", " ", "-", "G", "!"};
  const std::size_t positions[] = {0, 5, 11, 12, 20, 31, 43};
  for (const char* bad : bad_chars) {
    CHECK(!is_modhex_char(bad[0]));
    for (std::size_t pos : positions) {
      std::string tampered = good;
      tampered[pos] = bad[0];
      std::size_t reported = 0;
      CHECK(modhex_decode_otp(tampered, decoded, &reported) == Error::InvalidModHexChar);
      CHECK(reported == pos);
    }
  }

  std::size_t unused = 0;
  CHECK(modhex_decode_otp(good, decoded, &unused) == Error::Ok);
  CHECK(modhex_encode(decoded) == good);  // 编码规范唯一、可往返
}

TEST_CASE(test_modhex_roundtrip_deterministic) {
  std::array<uint8_t, kDecodedOtpBytes> raw{};
  uint32_t state = 0x12345678u;
  for (std::size_t i = 0; i < raw.size(); ++i) {
    state = state * 1664525u + 1013904223u;
    raw[i] = static_cast<uint8_t>(state >> 16);
  }
  const std::string text = modhex_encode(raw);
  CHECK(text.size() == kOtpTextLength);
  DecodedOtp decoded{};
  CHECK(modhex_decode_otp(text, decoded) == Error::Ok);
  CHECK(decoded == raw);
}

// ---------------------------------------------------------------------------
// AES-128 标准已知答案向量（FIPS-197 / SP 800-38A）
// ---------------------------------------------------------------------------

TEST_CASE(test_aes128_nist_known_answer) {
  AesKey key1{};
  CHECK(hex_decode_fixed("000102030405060708090a0b0c0d0e0f", key1));
  const PlaintextBlock plain1{0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                              0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
  PlaintextBlock cipher1_expected{};
  CHECK(hex_decode_fixed("69c4e0d86a7b0430d8cdb78070b4c55a", cipher1_expected));

  PlaintextBlock cipher1{};
  aes128_encrypt_block(key1, plain1, cipher1);
  CHECK(cipher1 == cipher1_expected);
  CHECK(hex_encode(cipher1) == "69c4e0d86a7b0430d8cdb78070b4c55a");

  PlaintextBlock recovered1{};
  aes128_decrypt_block(key1, cipher1_expected, recovered1);
  CHECK(recovered1 == plain1);

  AesKey key2{};
  CHECK(hex_decode_fixed("2b7e151628aed2a6abf7158809cf4f3c", key2));
  const PlaintextBlock plain2{0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96,
                              0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a};
  PlaintextBlock cipher2{};
  aes128_encrypt_block(key2, plain2, cipher2);
  CHECK(hex_encode(cipher2) == "3ad77bb40d7a3660a89ecaf32466ef97");

  PlaintextBlock recovered2{};
  aes128_decrypt_block(key2, cipher2, recovered2);
  CHECK(recovered2 == plain2);
}

TEST_CASE(test_aes128_key_schedule_reuse_and_roundtrip) {
  const Fixture fx;
  uint8_t round_keys[176];
  aes128_expand_key(fx.key, round_keys);

  std::array<PlaintextBlock, 4> blocks{};
  for (std::size_t b = 0; b < blocks.size(); ++b) {
    for (std::size_t i = 0; i < kPlaintextBytes; ++i)
      blocks[b][i] = static_cast<uint8_t>((b * 31u + i * 7u + 0x5Au) & 0xFFu);
  }
  for (const PlaintextBlock& block : blocks) {
    PlaintextBlock encrypted{};
    PlaintextBlock decrypted{};
    aes128_encrypt_block_rk(round_keys, block.data(), encrypted.data());
    aes128_decrypt_block_rk(round_keys, encrypted.data(), decrypted.data());
    CHECK(decrypted == block);
    CHECK(encrypted != block);
  }
}

// ---------------------------------------------------------------------------
// CRC-16 / ISO-IEC 13239 剩余值
// ---------------------------------------------------------------------------

TEST_CASE(test_crc16_iso13239_known_answer_and_residual) {
  const char* digits = "123456789";
  const uint16_t raw =
      crc16_iso13239(reinterpret_cast<const uint8_t*>(digits), 9);
  std::cout << "      [info] crc16(\"123456789\") raw=0x" << std::hex << raw
            << " 标准异或输出=0x" << static_cast<uint16_t>(raw ^ 0xFFFFu) << std::dec
            << '\n';
  // CRC-16/X-25(ISO 13239 HDLC) 校验值 0x906E（含 xorout=0xFFFF），
  // 本库返回异或前的反射寄存器原值 0x6F91。
  CHECK(raw == 0x6F91u);
  CHECK(static_cast<uint16_t>(raw ^ 0xFFFFu) == 0x906Eu);

  const Fixture fx;
  for (uint16_t use = 0; use < 6; ++use) {
    const std::string otp = build_otp(fx, use, static_cast<uint8_t>(use & 0xFFu));
    PublicId pid{};
    PlaintextBlock ciphertext{};
    split_otp(otp, pid, ciphertext);
    PlaintextBlock plaintext{};
    aes128_decrypt_block(fx.key, ciphertext, plaintext);
    CHECK(crc16_iso13239(plaintext) == kIso13239CrcResidual);
    CHECK(yubi_crc_residual_valid(plaintext));
  }
}

// ---------------------------------------------------------------------------
// 真实 YubiKey 演示向量（Ruby yubikey README / Homebrew libyubikey 测试 /
// Debian ykclient README 多处交叉确认）：
//   key(hex) = ecde18dbe76fbd0c33330f1c354871db
//   OTP(40 字符 = 8 字符可变长 Public ID "dteffuje" + 32 字符密文)
//     dteffujehknhfjbrjnlnldnhcujvddbikngjrtgh
//   文档预期：UID=8792ebfe26cc，insert/use counter=19，session counter=17，
//             timestamp=49712；解密明文应为
//             8792ebfe26cc130030c20011c89f23c8，CRC 剩余 0xF0B8。
// 本任务线格式固定为 44 字符 / 6 字节 Public ID；这里取真实 16 字节密文块
// 包装进标准 44 字符 OTP，走完整 Verifier 流水线做端到端金标准核验。
// ---------------------------------------------------------------------------

TEST_CASE(test_real_yubico_golden_vector) {
  const std::string key_hex = "ecde18dbe76fbd0c33330f1c354871db";
  const std::string legacy_otp = "dteffujehknhfjbrjnlnldnhcujvddbikngjrtgh";
  const std::string expected_plain_hex = "8792ebfe26cc130030c20011c89f23c8";
  const PrivateUid expected_uid{0x87, 0x92, 0xEB, 0xFE, 0x26, 0xCC};

  AesKey key{};
  CHECK(hex_decode_fixed(key_hex, key));

  // 40 字符 legacy 向量：通用 ModHex 解码为 20 字节 = 4 字节身份 + 16 字节密文。
  std::vector<uint8_t> legacy_raw;
  CHECK(modhex_decode(legacy_otp, legacy_raw) == Error::Ok);
  CHECK(legacy_raw.size() == 20);
  PlaintextBlock real_cipher{};
  for (std::size_t i = 0; i < kPlaintextBytes; ++i) real_cipher[i] = legacy_raw[4 + i];

  PlaintextBlock plaintext{};
  aes128_decrypt_block(key, real_cipher, plaintext);
  CHECK(hex_encode(plaintext) == expected_plain_hex);
  CHECK(crc16_iso13239(plaintext) == kIso13239CrcResidual);
  CHECK(yubi_crc_residual_valid(plaintext));

  const OtpPlaintext fields = otp_parse_plaintext(plaintext);
  CHECK(fields.uid == expected_uid);
  CHECK(fields.use_ctr == 19);
  CHECK(fields.session_ctr == 17);
  CHECK(fields.timestamp_8hz() == 49712u);
  const std::array<uint8_t, kRandomBytes> expected_random{0xC8, 0x9F};
  CHECK(fields.random == expected_random);
  CHECK(fields.crc_stored == 0xC823u);

  // 线格式 CRC 字段约定：存储值 == ~crc16(前 14 字节)（小端）。
  const uint16_t register_crc = crc16_iso13239(plaintext.data(), 14);
  CHECK(fields.crc_stored == static_cast<uint16_t>(register_crc ^ 0xFFFFu));

  // 包装为任务规定的 44 字符 / 6 字节 Public ID 标准 OTP（密文块为真实数据）。
  const PublicId standard_pid{};  // 6 个 0x00 -> ModHex "cccccccccccc"
  const std::string standard_otp = modhex_encode(standard_pid, real_cipher);
  CHECK(standard_otp.size() == kOtpTextLength);
  CHECK(standard_otp.substr(0, kPublicIdTextLength) == "cccccccccccc");

  auto* memory_store = new InMemoryStateStore();
  std::unique_ptr<IStateStore> owned_store(memory_store);
  Verifier verifier(std::move(owned_store));
  CHECK(verifier.bind(TokenBinding{standard_pid, key, expected_uid}) == Error::Ok);

  const VerifyResult first = verifier.verify(standard_otp);
  CHECK(first.accepted);
  CHECK(first.error == Error::Ok);
  CHECK(first.otp.use_ctr == 19);
  CHECK(first.otp.session_ctr == 17);
  CHECK(state_is(first.state_after, 19, 17));

  const VerifyResult replay = verifier.verify(standard_otp);
  CHECK(!replay.accepted);
  CHECK(replay.error == Error::CounterReplay);
  CHECK(memory_store->size() == 1);
}

// ---------------------------------------------------------------------------
// 计数器元组字典序策略（纯函数）
// ---------------------------------------------------------------------------

TEST_CASE(test_counter_policy_lexicographic) {
  const CounterState unseen{};
  CHECK(Verifier::evaluate_counter(unseen, 0, 0) == Error::Ok);  // 首次建立基线

  const CounterState current{5, 3, true};
  CHECK(Verifier::evaluate_counter(current, 5, 4) == Error::Ok);     // 会话层递增
  CHECK(Verifier::evaluate_counter(current, 6, 0) == Error::Ok);     // use 层递增，会话归零合法
  CHECK(Verifier::evaluate_counter(current, 6, 255) == Error::Ok);
  CHECK(Verifier::evaluate_counter(current, 5, 3) == Error::CounterReplay);
  CHECK(Verifier::evaluate_counter(current, 5, 2) == Error::CounterRollback);
  CHECK(Verifier::evaluate_counter(current, 4, 9) == Error::CounterRollback);  // use 回退

  CHECK(Verifier::tuple_less(4, 9, 5, 3));
  CHECK(Verifier::tuple_less(5, 2, 5, 3));
  CHECK(!Verifier::tuple_less(5, 3, 5, 3));
  CHECK(!Verifier::tuple_less(6, 0, 5, 255));
}

// ---------------------------------------------------------------------------
// 正常推进：use 层与 session 层交替递增
// ---------------------------------------------------------------------------

TEST_CASE(test_normal_counter_progression) {
  const Fixture fx;
  auto memory_store = std::make_unique<InMemoryStateStore>();
  InMemoryStateStore* raw = memory_store.get();
  Verifier verifier(std::move(memory_store));
  CHECK(verifier.bind(fx.binding()) == Error::Ok);

  const std::array<std::pair<uint16_t, uint8_t>, 6> sequence = {{
      {1, 0}, {1, 1}, {2, 0}, {2, 1}, {3, 255}, {4, 0}}};
  for (const auto& step : sequence) {
    const std::string otp = build_otp(fx, step.first, step.second);
    const VerifyResult result = verifier.verify(otp);
    if (!result.accepted) {
      std::cout << "      [info] unexpected rejection at (" << step.first << ','
                << static_cast<unsigned>(step.second) << "): " << result.error_name()
                << '\n';
    }
    CHECK(result.accepted);
    CHECK(result.error == Error::Ok);
    CHECK(result.state_after.use_ctr == step.first);
    CHECK(result.state_after.session_ctr == step.second);
    CHECK(result.state_after.seen);
  }

  CounterState persisted{};
  CHECK(raw->load(fx.pid, persisted) == Error::Ok);
  CHECK(state_is(persisted, 4, 0));
}

// ---------------------------------------------------------------------------
// 双层计数器重放：精确重放、会话层旧令牌、use 层旧令牌、同元组异载荷
// ---------------------------------------------------------------------------

TEST_CASE(test_double_layer_counter_replay) {
  const Fixture fx;
  auto* memory_store = new InMemoryStateStore();
  std::unique_ptr<IStateStore> owned_store(memory_store);
  Verifier verifier(std::move(owned_store));
  CHECK(verifier.bind(fx.binding()) == Error::Ok);

  const std::string t_1_0 = build_otp(fx, 1, 0, 0x111111u, {0x01, 0x01});
  const std::string t_1_1 = build_otp(fx, 1, 1, 0x111112u, {0x01, 0x02});
  CHECK(verifier.verify(t_1_0).accepted);
  CHECK(verifier.verify(t_1_1).accepted);

  // 精确重放最近一枚 OTP（两层计数器完全相同）。
  VerifyResult exact_replay = verifier.verify(t_1_1);
  CHECK(!exact_replay.accepted);
  CHECK(exact_replay.error == Error::CounterReplay);

  // 重放会话层旧令牌 (1,0)：相对当前 (1,1) 字典序回退。
  VerifyResult session_old = verifier.verify(t_1_0);
  CHECK(session_old.error == Error::CounterRollback);

  // 同一计数器元组 (1,1) 但随机数/时间戳不同：计数器位置已消费，仍按重放拒绝。
  const std::string t_1_1_alt = build_otp(fx, 1, 1, 0x222222u, {0x09, 0x09});
  CHECK(verifier.verify(t_1_1_alt).error == Error::CounterReplay);

  // 失败请求不得推进状态。
  CounterState state{};
  CHECK(memory_store->load(fx.pid, state) == Error::Ok);
  CHECK(state_is(state, 1, 1));

  // 推进到 (1,2) 后，旧的 (1,1) 与 (1,0) 分别在会话/use 视角构成回退。
  CHECK(verifier.verify(build_otp(fx, 1, 2)).accepted);
  CHECK(verifier.verify(t_1_1).error == Error::CounterRollback);
  CHECK(verifier.verify(t_1_0).error == Error::CounterRollback);

  // use 层推进到 (2,0)：元组严格增大（use 优先）。
  CHECK(verifier.verify(build_otp(fx, 2, 0)).accepted);
  CHECK(memory_store->load(fx.pid, state) == Error::Ok);
  CHECK(state_is(state, 2, 0));

  // use 层回退的克隆令牌，即使会话计数器很大也拒绝。
  CHECK(verifier.verify(build_otp(fx, 1, 255)).error == Error::CounterRollback);
}

// ---------------------------------------------------------------------------
// 克隆导致的计数器回退（预置高水位状态）
// ---------------------------------------------------------------------------

TEST_CASE(test_clone_counter_rollback_with_seeded_state) {
  const Fixture fx;
  auto* memory_store = new InMemoryStateStore();
  CHECK(memory_store->persist(fx.pid, CounterState{10, 5, true}) == Error::Ok);

  std::unique_ptr<IStateStore> owned_store(memory_store);
  Verifier verifier(std::move(owned_store));
  CHECK(verifier.bind(fx.binding()) == Error::Ok);

  CHECK(verifier.verify(build_otp(fx, 9, 2)).error == Error::CounterRollback);
  CHECK(verifier.verify(build_otp(fx, 10, 4)).error == Error::CounterRollback);
  CHECK(verifier.verify(build_otp(fx, 10, 5)).error == Error::CounterReplay);

  const VerifyResult advanced = verifier.verify(build_otp(fx, 10, 6));
  CHECK(advanced.accepted);
  CounterState state{};
  CHECK(memory_store->load(fx.pid, state) == Error::Ok);
  CHECK(state_is(state, 10, 6));

  // 回退尝试后高水位保持不变。
  CHECK(verifier.verify(build_otp(fx, 10, 0)).error == Error::CounterRollback);
  CHECK(memory_store->load(fx.pid, state) == Error::Ok);
  CHECK(state_is(state, 10, 6));
}

// ---------------------------------------------------------------------------
// UID 不匹配 / 未知 Public ID / 输入长度与字符
// ---------------------------------------------------------------------------

TEST_CASE(test_uid_mismatch_rejected_without_state) {
  const Fixture fx;
  auto* memory_store = new InMemoryStateStore();
  std::unique_ptr<IStateStore> owned_store(memory_store);
  Verifier verifier(std::move(owned_store));
  CHECK(verifier.bind(fx.binding()) == Error::Ok);

  const PrivateUid other_uid{0xFF, 0xFE, 0xFD, 0xFC, 0xFB, 0xFA};
  const std::string wrong_uid =
      build_otp(fx, 1, 0, 0x123456u, {0xAA, 0xBB}, &other_uid);
  const VerifyResult result = verifier.verify(wrong_uid);
  CHECK(!result.accepted);
  CHECK(result.error == Error::UidMismatch);

  CounterState state{};
  CHECK(memory_store->load(fx.pid, state) == Error::Ok);
  CHECK(!state.seen);  // UID 校验先于状态机，绝不建立基线
}

TEST_CASE(test_unknown_public_id) {
  const Fixture fx;
  Verifier verifier;  // 空绑定表
  const VerifyResult result = verifier.verify(build_otp(fx, 1, 0));
  CHECK(result.error == Error::UnknownPublicId);
  CHECK(result.public_id == fx.pid);

  // 绑定了另一枚令牌时，本令牌仍查无绑定。
  Fixture other;
  other.pid = {0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x01};
  CHECK(verifier.bind(other.binding()) == Error::Ok);
  CHECK(verifier.verify(build_otp(fx, 1, 0)).error == Error::UnknownPublicId);
}

TEST_CASE(test_verifier_input_validation_codes) {
  const Fixture fx;
  Verifier verifier;
  CHECK(verifier.bind(fx.binding()) == Error::Ok);

  CHECK(verifier.verify("").error == Error::InvalidOtpLength);
  const std::string good = build_otp(fx, 1, 0);

  const VerifyResult length_result = verifier.verify(good.substr(0, 43));
  CHECK(length_result.error == Error::InvalidOtpLength);
  CHECK(length_result.error_offset == 43);

  std::string bad_char = good;
  bad_char[7] = 'a';  // 非 ModHex 字符
  const VerifyResult char_result = verifier.verify(bad_char);
  CHECK(char_result.error == Error::InvalidModHexChar);
  CHECK(char_result.error_offset == 7);
}

// ---------------------------------------------------------------------------
// 损坏密文拒绝，且失败不推进状态；随后合法高计数器令牌仍可通过
// ---------------------------------------------------------------------------

TEST_CASE(test_corrupt_ciphertext_rejected_and_state_unchanged) {
  const Fixture fx;
  auto* memory_store = new InMemoryStateStore();
  std::unique_ptr<IStateStore> owned_store(memory_store);
  Verifier verifier(std::move(owned_store));
  CHECK(verifier.bind(fx.binding()) == Error::Ok);

  const std::string t_1_0 = build_otp(fx, 1, 0);
  CHECK(verifier.verify(t_1_0).accepted);

  // 1) 密文区（字符位置 12..43）翻转一个 ModHex 字符 -> AES 雪崩 -> CRC 失败。
  const std::string ahead = build_otp(fx, 2, 0, 0x333333u, {0x02, 0x02});
  std::string tampered = ahead;
  tampered[30] = different_modhex_char(tampered[30]);
  const VerifyResult tampered_result = verifier.verify(tampered);
  CHECK(!tampered_result.accepted);
  CHECK(tampered_result.error == Error::CrcMismatch);

  // 2) 确定性损坏：封包后直接破坏 CRC 字段字节。
  const std::string bad_crc =
      build_otp(fx, 2, 0, 0x333333u, {0x02, 0x02}, nullptr, true);
  CHECK(verifier.verify(bad_crc).error == Error::CrcMismatch);

  // 3) 状态仍停在 (1,0)。
  CounterState state{};
  CHECK(memory_store->load(fx.pid, state) == Error::Ok);
  CHECK(state_is(state, 1, 0));

  // 4) 未损坏的 (2,0) 正常接受，证明两次损坏请求均未推进状态。
  const VerifyResult recovered = verifier.verify(ahead);
  CHECK(recovered.accepted);
  CHECK(state_is(recovered.state_after, 2, 0));
}

// ---------------------------------------------------------------------------
// 明文字段边界（0xFFFF / 0xFF / 24-bit 时间戳 / 随机数）
// ---------------------------------------------------------------------------

TEST_CASE(test_plaintext_field_boundaries) {
  const Fixture fx;
  const std::string otp = build_otp(fx, 0xFFFF, 0xFF, 0xFFFFFFu, {0x12, 0x34});
  PublicId pid{};
  PlaintextBlock ciphertext{};
  split_otp(otp, pid, ciphertext);
  PlaintextBlock plaintext{};
  aes128_decrypt_block(fx.key, ciphertext, plaintext);

  const OtpPlaintext fields = otp_parse_plaintext(plaintext);
  CHECK(fields.uid == fx.uid);
  CHECK(fields.use_ctr == 0xFFFFu);
  CHECK(fields.session_ctr == 0xFFu);
  CHECK(fields.timestamp_8hz() == 0xFFFFFFu);
  CHECK(fields.random[0] == 0x12u);
  CHECK(fields.random[1] == 0x34u);
  CHECK(yubi_crc_residual_valid(plaintext));
}

// ---------------------------------------------------------------------------
// 文件持久化：跨 Verifier 实例恢复状态、重放被持久化状态拦截
// ---------------------------------------------------------------------------

TEST_CASE(test_file_state_persistence_across_instances) {
  ScopedTempDir temp_dir("persist");
  const Fixture fx;

  {
    auto store = std::make_unique<FileStateStore>(temp_dir.str());
    Verifier verifier(std::move(store));
    CHECK(verifier.bind(fx.binding()) == Error::Ok);
    CHECK(verifier.verify(build_otp(fx, 7, 3)).accepted);
    CHECK(verifier.verify(build_otp(fx, 7, 4)).accepted);
  }

  // 新进程语义：新 Verifier + 同一状态目录，状态必须被恢复。
  {
    auto store = std::make_unique<FileStateStore>(temp_dir.str());
    Verifier verifier(std::move(store));
    CHECK(verifier.bind(fx.binding()) == Error::Ok);

    const VerifyResult replay = verifier.verify(build_otp(fx, 7, 4));
    CHECK(!replay.accepted);
    CHECK(replay.error == Error::CounterReplay);

    const VerifyResult next = verifier.verify(build_otp(fx, 8, 0));
    CHECK(next.accepted);
    CHECK(state_is(next.state_after, 8, 0));
  }

  {
    FileStateStore store(temp_dir.str());
    CounterState state{};
    CHECK(store.load(fx.pid, state) == Error::Ok);
    CHECK(state_is(state, 8, 0));
    const std::string path = FileStateStore::state_file_path(temp_dir.str(), fx.pid);
    std::error_code ec;
    CHECK(fs::exists(path, ec));
    CHECK(!ec);
  }
}

TEST_CASE(test_file_state_missing_record_and_corruption_fail_closed) {
  ScopedTempDir temp_dir("state_io");
  const Fixture fx;

  // 不存在的目录/记录 -> 视为首次观测。
  {
    FileStateStore store(temp_dir.str() + "/never_created");
    CounterState state{};
    CHECK(store.load(fx.pid, state) == Error::Ok);
    CHECK(!state.seen);
  }

  const std::string record_path =
      FileStateStore::state_file_path(temp_dir.str(), fx.pid);
  {
    FileStateStore store(temp_dir.str());
    CHECK(store.persist(fx.pid, CounterState{3, 2, true}) == Error::Ok);
  }

  // 破坏记录内容（翻转 use_ctr 字节，CRC 完整性校验应失败）。
  {
    std::ifstream input(record_path, std::ios::binary);
    std::vector<uint8_t> record((std::istreambuf_iterator<char>(input)),
                                std::istreambuf_iterator<char>());
    CHECK(record.size() == 17);
    record[11] = static_cast<uint8_t>(record[11] ^ 0xFFu);
    std::ofstream output(record_path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(record.data()),
                 static_cast<std::streamsize>(record.size()));
  }
  {
    auto store = std::make_unique<FileStateStore>(temp_dir.str());
    Verifier verifier(std::move(store));
    CHECK(verifier.bind(fx.binding()) == Error::Ok);
    const VerifyResult result = verifier.verify(build_otp(fx, 9, 0));
    CHECK(result.error == Error::StateStoreError);  // fail-closed，不放行
  }

  // 持久化目标路径被普通文件阻塞 -> persist 报错。
  {
    std::ofstream blocker(temp_dir.path / "not_a_directory");
    blocker << "blocker";
    FileStateStore broken_store(temp_dir.str() + "/not_a_directory/state");
    CHECK(broken_store.persist(fx.pid, CounterState{1, 0, true}) ==
          Error::StateStoreError);
  }
}

// ---------------------------------------------------------------------------
// 绑定表管理
// ---------------------------------------------------------------------------

TEST_CASE(test_binding_registry_crud) {
  Verifier verifier;
  const TokenBinding binding = Fixture().binding();

  CHECK(verifier.bind(binding) == Error::Ok);
  CHECK(verifier.has_binding(binding.public_id));
  CHECK(verifier.binding_count() == 1);

  const std::optional<TokenBinding> fetched = verifier.binding(binding.public_id);
  CHECK(fetched.has_value());
  CHECK(fetched->aes_key == binding.aes_key);
  CHECK(fetched->private_uid == binding.private_uid);

  CHECK(verifier.unbind(binding.public_id));
  CHECK(!verifier.has_binding(binding.public_id));
  CHECK(verifier.binding_count() == 0);
  CHECK(!verifier.unbind(binding.public_id));
  CHECK(!verifier.binding(PublicId{}).has_value());

  // 空存储注入也能正常工作（构造函数兜底）。
  Verifier fallback(nullptr);
  CHECK(fallback.binding_count() == 0);
}

int main(int argc, char** argv) {
  const std::string filter = (argc > 1) ? std::string(argv[1]) : std::string();
  int ran = 0;
  for (const testfw::Case& test_case : testfw::cases()) {
    if (!filter.empty() && std::string(test_case.name).find(filter) == std::string::npos)
      continue;
    std::cout << "[ RUN  ] " << test_case.name << '\n';
    const int failures_before = testfw::g_failures;
    test_case.fn();
    ++ran;
    if (testfw::g_failures == failures_before) {
      std::cout << "[  OK  ] " << test_case.name << '\n';
    } else {
      std::cout << "[ FAIL ] " << test_case.name << '\n';
    }
  }
  std::cout << "\n==== " << ran << " case(s), " << testfw::g_checks
            << " check(s), " << testfw::g_failures << " failure(s) ====\n";
  return testfw::g_failures == 0 ? 0 : 1;
}
