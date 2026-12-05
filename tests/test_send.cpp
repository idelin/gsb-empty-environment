// send 库单元测试：覆盖选项解析编解码、RFC 3972 CGA 伪造/降级、
// RFC 3971 签名/Key Hash/Nonce、时间戳回退与重放状态机、
// 签名选项剥离等攻击场景。零外部测试框架，直接编译运行。

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "send/send.hpp"
#include "sha1.hpp"

using namespace send;
using send_test::Sha1;

using Bytes = std::vector<std::uint8_t>;

// ---------------------------------------------------------------------------
// 极简测试框架
// ---------------------------------------------------------------------------

static int g_cases = 0;
static int g_checks = 0;
static int g_failures = 0;

#define RUN_TEST(fn)                                     \
    do {                                                 \
        ++g_cases;                                       \
        std::printf("[ RUN  ] %s\n", #fn);               \
        fn();                                            \
    } while (0)

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::printf("  [FAIL] %s:%d  CHECK(%s)\n", __FILE__, __LINE__,  \
                        #cond);                                              \
        }                                                                    \
    } while (0)

#define CHECK_OK(result)                                                     \
    do {                                                                     \
        Result _r = (result);                                                \
        ++g_checks;                                                          \
        if (!_r.ok()) {                                                      \
            ++g_failures;                                                    \
            std::printf("  [FAIL] %s:%d  unexpected %s: %s\n", __FILE__,     \
                        __LINE__, errorName(_r.code), _r.detail.c_str());    \
        }                                                                    \
    } while (0)

#define CHECK_ERR(result, expected)                                          \
    do {                                                                     \
        Result _r = (result);                                                \
        ++g_checks;                                                          \
        if (_r.code != (expected)) {                                          \
            ++g_failures;                                                    \
            std::printf("  [FAIL] %s:%d  expected %s but got %s: %s\n",     \
                        __FILE__, __LINE__, errorName((expected)),            \
                        errorName(_r.code), _r.detail.c_str());              \
        }                                                                    \
    } while (0)

#define CHECK_EQ(actual, expected)                                           \
    do {                                                                     \
        auto _actual = (actual);                                              \
        auto _expected = (expected);                                          \
        ++g_checks;                                                          \
        if (!(_actual == _expected)) {                                        \
            ++g_failures;                                                    \
            std::printf("  [FAIL] %s:%d  CHECK_EQ(%s, %s)\n", __FILE__,      \
                        __LINE__, #actual, #expected);                        \
        }                                                                    \
    } while (0)

static std::string toHex(ByteView v) {
    static const char* h = "0123456789abcdef";
    std::string s;
    s.reserve(v.size() * 2);
    for (std::size_t i = 0; i < v.size(); ++i) {
        s.push_back(h[v[i] >> 4]);
        s.push_back(h[v[i] & 0x0F]);
    }
    return s;
}

static Bytes hexToBytes(const std::string& hex) {
    Bytes out;
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        int hi = nib(hex[i]);
        int lo = nib(hex[i + 1]);
        if (hi < 0 || lo < 0) break;
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return out;
}

static Bytes bytesOf(const std::string& s) { return Bytes(s.begin(), s.end()); }

static void appendBytes(Bytes& out, ByteView v) {
    out.insert(out.end(), v.begin(), v.end());
}

static Ipv6Address addrOrDie(const std::string& text) {
    Ipv6Address a{};
    if (!parseIpv6Address(text, a)) {
        std::printf("fatal: cannot parse IPv6 %s\n", text.c_str());
        std::abort();
    }
    return a;
}

// ---------------------------------------------------------------------------
// 注入式测试密码学：真实 SHA-1 (测试专用实现) + 确定性伪签名
// ---------------------------------------------------------------------------

static HashFunction testHashFn() {
    return [](ByteView d) { return Sha1::digestVec(d); };
}

static constexpr std::size_t FAKE_SIG_LEN = 32;

// 测试签名 = 两段 SHA-1 派生的 32 字节确定性令牌；验签回调重算比对。
static Bytes fakeSign(ByteView keyDer, ByteView data) {
    Bytes seed1;
    seed1.push_back(0x01);
    appendBytes(seed1, keyDer);
    appendBytes(seed1, data);
    Bytes d1 = Sha1::digestVec(ByteView(seed1));

    Bytes seed2;
    seed2.push_back(0x02);
    appendBytes(seed2, keyDer);
    appendBytes(seed2, data);
    Bytes d2 = Sha1::digestVec(ByteView(seed2));

    Bytes sig(FAKE_SIG_LEN, 0);
    std::memcpy(sig.data(), d1.data(), 20);
    std::memcpy(sig.data() + 20, d2.data(), 12);
    return sig;
}

static bool fakeVerify(ByteView key, ByteView sig, ByteView data) {
    if (sig.size() != FAKE_SIG_LEN) return false;
    Bytes expected = fakeSign(key, data);
    return constantTimeEqual(sig, ByteView(expected));
}

static CryptoCallbacks fakeCrypto() {
    CryptoCallbacks c;
    c.hash = testHashFn();
    c.verify_signature = [](ByteView key, ByteView sig, ByteView data) {
        return fakeVerify(key, sig, data);
    };
    c.signature_length = [](ByteView) { return FAKE_SIG_LEN; };
    return c;
}

// 把任意测试密钥材料封装成 DER SEQUENCE TLV (库据此切分公钥边界)。
static Bytes derSequence(ByteView content) {
    Bytes out;
    out.push_back(0x30);
    CHECK(content.size() < 0x80);
    out.push_back(static_cast<std::uint8_t>(content.size()));
    appendBytes(out, content);
    return out;
}

static Bytes deterministicBytes(std::uint8_t seed, std::size_t n) {
    Bytes b(n, 0);
    std::uint32_t x = 0x12345678u ^ (static_cast<std::uint32_t>(seed) * 0x9E3779B9u + 1);
    for (std::size_t i = 0; i < n; ++i) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        b[i] = static_cast<std::uint8_t>(x >> 24);
    }
    return b;
}

// ---------------------------------------------------------------------------
// CGA 夹具构造 (与库使用同一套 RFC 3972 算法回调)
// ---------------------------------------------------------------------------

struct CgaFixture {
    Ipv6Address source{};
    Bytes modifier;
    Bytes prefix;
    std::uint8_t collision_count = 0;
    std::uint8_t sec = 0;
    Bytes key_der;
    Bytes extensions;
    Bytes cga_parameters;
    Bytes cga_option;
};

static Bytes buildCgaParameters(const Bytes& modifier, const Bytes& prefix,
                                std::uint8_t collisionCount, const Bytes& keyDer,
                                const Bytes& extensions) {
    Bytes params;
    appendBytes(params, ByteView(modifier));
    appendBytes(params, ByteView(prefix));
    params.push_back(collisionCount);
    appendBytes(params, ByteView(keyDer));
    appendBytes(params, ByteView(extensions));
    return params;
}

// sec>0 且 bruteForce 时暴力搜索 Modifier 以满足 16*sec 个 Hash2 前导零。
static CgaFixture makeCga(std::uint8_t sec, std::uint8_t modifierSeed,
                          bool bruteForce = false, std::uint8_t collisionCount = 0) {
    CgaFixture f;
    f.prefix = {0x20, 0x01, 0x0D, 0xB8, 0x00, 0x00, 0x00, 0x00};  // 2001:db8::/64
    f.key_der = derSequence(ByteView(bytesOf("SEND-TEST-PUBLIC-KEY-0001")));
    f.extensions = {};
    f.collision_count = collisionCount;
    f.sec = sec;
    f.modifier = deterministicBytes(modifierSeed, 16);

    std::uint64_t attempts = 0;
    for (;;) {
        f.cga_parameters = buildCgaParameters(f.modifier, f.prefix, f.collision_count,
                                               f.key_der, f.extensions);
        Bytes hash1 = Sha1::digestVec(ByteView(f.cga_parameters));

        f.source.fill(0);
        std::copy(f.prefix.begin(), f.prefix.end(), f.source.begin());
        f.source[8] = static_cast<std::uint8_t>((hash1[0] & 0x1C) | (sec << 5));
        for (int i = 1; i < 8; ++i) f.source[8 + i] = hash1[i];

        bool workOk = true;
        if (sec > 0) {
            Bytes h2Input = buildHash2Input(ByteView(f.modifier), f.collision_count,
                                            ByteView(f.key_der), ByteView(f.extensions));
            Bytes hash2 = Sha1::digestVec(ByteView(h2Input));
            unsigned zeros = countLeadingZeroBits(ByteView(hash2.data(), 14));
            workOk = zeros >= 16u * sec;
        }
        if (workOk || !bruteForce) break;

        ++attempts;
        if (attempts > 2'000'000) {
            std::printf("fatal: CGA Sec=%d brute force failed\n", sec);
            std::abort();
        }
        for (int i = 15; i >= 8; --i) {  // Modifier 低 8 字节作为计数器
            if (++f.modifier[i] != 0) break;
        }
    }

    f.cga_option = encodeCgaOption(ByteView(f.modifier), ByteView(f.prefix),
                                   f.collision_count, ByteView(f.key_der),
                                   ByteView(f.extensions));
    return f;
}

// 把任意选项字节包装成一个最小 RA 报文 (RA 选项区从偏移 16 开始)。
static Bytes wrapRaWithOptions(const Bytes& options) {
    Bytes packet(16, 0);
    packet[0] = icmp_type::ROUTER_ADVERTISEMENT;
    packet[4] = 64;  // Cur Hop Limit
    appendBytes(packet, ByteView(options));
    return packet;
}

static ParsedNdMessage parseOrDie(const Bytes& packet) {
    ParsedNdMessage message;
    Result r = parseNdMessage(ByteView(packet), message);
    CHECK_OK(r);
    return message;
}

// 持有包装后的报文字节与解析结果，保证所有 ByteView 在测试作用域内有效。
struct ParsedPacket {
    Bytes bytes;
    ParsedNdMessage msg;
};

static ParsedPacket parseWrapped(const Bytes& options) {
    ParsedPacket p;
    p.bytes = wrapRaWithOptions(options);
    p.msg = parseOrDie(p.bytes);
    return p;
}

// ---------------------------------------------------------------------------
// 完整 SEND ND 报文构造 (用于端到端流水线测试)
// ---------------------------------------------------------------------------

struct MsgSpec {
    std::uint8_t type = icmp_type::ROUTER_ADVERTISEMENT;
    Ipv6Address src{};
    Ipv6Address dst = addrOrDie("ff02::1");
    Ipv6Address target = addrOrDie("2001:db8::1");
    std::uint8_t na_flags = 0x80;  // NA: R=1 ( unsolicited router advert )
    std::uint8_t ra_flags = 0x00;
    std::uint64_t ts_ticks = 1767225600ULL * TS_TICKS_PER_SECOND;  // 2026-01-01 UTC
    Bytes nonce = bytesOf("ra-nonce-0123456789abc");  // 22 字节 -> 选项恰好 24 字节无填充
    const CgaFixture* cga = nullptr;
    bool with_timestamp = true;
    bool with_nonce = true;
    bool with_signature = true;
    bool recommended_order = true;  // CGA -> Nonce -> Timestamp -> RSA
};

struct BuiltMsg {
    Bytes packet;
    Bytes signed_octets;
    Bytes signature;
    std::size_t sig_offset = 0;
};

static Bytes ndpFixedHeader(const MsgSpec& spec) {
    Bytes header;
    if (spec.type == icmp_type::ROUTER_ADVERTISEMENT) {
        header.push_back(64);                 // Cur Hop Limit
        header.push_back(spec.ra_flags);      // Flags
        appendBe16(header, 1800);             // Router Lifetime
        appendBe32(header, 0);                // Reachable Time
        appendBe32(header, 0);                // Retrans Timer
    } else if (spec.type == icmp_type::NEIGHBOR_SOLICITATION ||
               spec.type == icmp_type::NEIGHBOR_ADVERTISEMENT) {
        header.push_back(spec.type == icmp_type::NEIGHBOR_ADVERTISEMENT ? spec.na_flags : 0);
        header.push_back(0);
        header.push_back(0);
        header.push_back(0);  // Reserved
        appendBytes(header, ByteView(spec.target));
    } else {
        header.insert(header.end(), 4, 0);  // RS/其他: Reserved
    }
    return header;
}

static BuiltMsg buildMessage(const MsgSpec& spec) {
    BuiltMsg built;
    const CgaFixture& cga = *spec.cga;

    Bytes cga_opt = cga.cga_option;
    Bytes ts_opt = spec.with_timestamp ? encodeTimestampOption(spec.ts_ticks) : Bytes{};
    Bytes nonce_opt = (spec.with_nonce && !spec.nonce.empty())
                          ? encodeNonceOption(ByteView(spec.nonce))
                          : Bytes{};
    Bytes key_hash = Sha1::digestVec(ByteView(cga.key_der));
    key_hash.resize(16);

    Bytes ndp = ndpFixedHeader(spec);

    Bytes before_sig;
    Bytes after_sig;
    if (spec.recommended_order) {
        appendBytes(before_sig, ByteView(cga_opt));
        appendBytes(before_sig, ByteView(nonce_opt));
        appendBytes(before_sig, ByteView(ts_opt));
    } else {
        // 类型序号顺序 11 -> 12 -> 13 -> 14：签名只覆盖其之前的 CGA 选项。
        appendBytes(before_sig, ByteView(cga_opt));
        appendBytes(after_sig, ByteView(ts_opt));
        appendBytes(after_sig, ByteView(nonce_opt));
    }

    // 先用定长零签名占位计算 ICMPv6 校验和与规范化签名串。
    Bytes placeholder_sig(FAKE_SIG_LEN, 0);
    Bytes rsa_placeholder =
        encodeRsaSignatureOption(ByteView(key_hash.data(), 16), ByteView(placeholder_sig));

    Bytes provisional;
    provisional.push_back(spec.type);
    provisional.push_back(0);
    appendBe16(provisional, 0);  // Checksum = 0
    appendBytes(provisional, ByteView(ndp));
    appendBytes(provisional, ByteView(before_sig));
    if (spec.with_signature) appendBytes(provisional, ByteView(rsa_placeholder));
    appendBytes(provisional, ByteView(after_sig));

    std::uint16_t checksum = icmpv6Checksum(spec.src, spec.dst, ByteView(provisional));

    built.signed_octets = buildSignedOctets(ByteView(SEND_CGA_MESSAGE_TAG), spec.src, spec.dst,
                                             spec.type, 0, checksum, ByteView(ndp),
                                             ByteView(before_sig));
    built.signature = fakeSign(ByteView(cga.key_der), ByteView(built.signed_octets));

    Bytes rsa_opt = spec.with_signature
                        ? encodeRsaSignatureOption(ByteView(key_hash.data(), 16),
                                                   ByteView(built.signature))
                        : Bytes{};

    Bytes packet;
    packet.push_back(spec.type);
    packet.push_back(0);
    appendBe16(packet, checksum);
    appendBytes(packet, ByteView(ndp));
    appendBytes(packet, ByteView(before_sig));
    built.sig_offset = packet.size();
    if (spec.with_signature) appendBytes(packet, ByteView(rsa_opt));
    appendBytes(packet, ByteView(after_sig));
    built.packet = std::move(packet);
    return built;
}

static Verdict verifyInput(SendValidator& validator, const BuiltMsg& message,
                           const MsgSpec& spec, std::uint64_t arrivalTicks,
                           NonceTracker* tracker = nullptr, ByteView expectedNonce = {}) {
    VerifyInput input;
    input.packet = ByteView(message.packet);
    input.source = spec.src;
    input.destination = spec.dst;
    input.arrival_ticks = arrivalTicks;
    input.expected_nonce = expectedNonce;
    input.nonces = tracker;
    return validator.verify(input);
}

static const OptionRecord* findOption(const ParsedNdMessage& message, std::uint8_t type) {
    for (const OptionRecord& rec : message.options.records)
        if (rec.type == type) return &rec;
    return nullptr;
}

// ---------------------------------------------------------------------------
// 测试用例
// ---------------------------------------------------------------------------

static void test_sha1_known_answers() {
    CHECK_EQ(toHex(Sha1::digest(ByteView(bytesOf("abc")))),
             std::string("a9993e364706816aba3e25717850c26c9cd0d89d"));
    CHECK_EQ(toHex(Sha1::digest(ByteView(Bytes{}))),
             std::string("da39a3ee5e6b4b0d3255bfef95601890afd80709"));
    const std::string long_msg =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK_EQ(toHex(Sha1::digest(ByteView(bytesOf(long_msg)))),
             std::string("84983e441c3bd26ebaae4aa1f95129e5e54670f1"));
    CHECK_EQ(toHex(Sha1::digest(ByteView(std::string(1000, 'a')))),
             std::string("291e9a6c66994949b57ba5e650361e98fc36b1ba"));
}

static void test_byte_view_and_ipv6() {
    Bytes v = {0x01, 0x02, 0x03, 0x04};
    ByteView bv(v);
    CHECK_EQ(bv.size(), 4u);
    CHECK(bv[2] == 0x03);
    CHECK(bv.subspan(1, 2).equals(ByteView(Bytes{0x02, 0x03})));
    CHECK(constantTimeEqual(ByteView(Bytes{1, 2}), ByteView(Bytes{1, 2})));
    CHECK(!constantTimeEqual(ByteView(Bytes{1, 2}), ByteView(Bytes{1, 3})));

    Ipv6Address a = addrOrDie("2001:db8::1");
    CHECK(a[0] == 0x20 && a[1] == 0x01 && a[2] == 0x0D && a[3] == 0xB8);
    CHECK(a[14] == 0 && a[15] == 1);
    CHECK(ipv6ToString(a) == "2001:db8::1");
    Ipv6Address loop = addrOrDie("::1");
    CHECK(loop[15] == 1);
    CHECK(ipv6ToString(loop) == "::1");
    Ipv6Address link = addrOrDie("fe80::1234");
    CHECK(link[0] == 0xFE && link[1] == 0x80 && link[14] == 0x12 && link[15] == 0x34);

    Ipv6Address bad{};
    CHECK(!parseIpv6Address("not-an-ipv6", bad));
    CHECK(!parseIpv6Address("gggg::1", bad));
    CHECK(!parseIpv6Address("2001:db8::1::2", bad));
}

static void test_timestamp_nonce_codec() {
    const std::uint64_t ts = tsTicksFromParts(1767225600ULL, 0x8000);
    Bytes opt = encodeTimestampOption(ts);
    CHECK_EQ(opt.size(), 16u);
    CHECK(opt[0] == opt_type::TIMESTAMP);
    CHECK(opt[1] == 2);
    CHECK(opt[2] == 0 && opt[3] == 0);
    CHECK(loadBe64(opt.data() + 4) == ts);
    CHECK((ts >> 16) == 1767225600ULL);
    CHECK(static_cast<std::uint16_t>(ts & 0xFFFF) == 0x8000);

    // 经过完整报文解析路径验证 48/16 位切分。
    Bytes ts_packet = wrapRaWithOptions(opt);
    ParsedNdMessage ts_msg = parseOrDie(ts_packet);
    CHECK_EQ(ts_msg.options.timestamp.size(), 1u);
    CHECK_EQ(ts_msg.options.timestamp.front().whole_seconds, 1767225600ULL);
    CHECK_EQ(ts_msg.options.timestamp.front().fraction16,
             static_cast<std::uint16_t>(0x8000));
    CHECK(ts_msg.options.timestamp.front().ticks == ts);

    Bytes nonce = deterministicBytes(3, 16);
    Bytes nopt = encodeNonceOption(ByteView(nonce));
    CHECK(nopt[0] == opt_type::NONCE);
    CHECK_EQ(nopt.size(), 24u);  // 2 + 16 = 18 -> 8 对齐 24
    CHECK(nopt[1] == 3);
    CHECK(ByteView(nopt.data() + 2, 16).equals(ByteView(nonce)));
}

static void test_cga_valid_sec0_and_fields() {
    CgaFixture cga = makeCga(0, 11);
    Bytes packet = wrapRaWithOptions(cga.cga_option);
    ParsedNdMessage msg = parseOrDie(packet);
    CHECK_EQ(msg.options.cga.size(), 1u);
    const CgaOption& parsed = msg.options.cga.front();
    CHECK(parsed.modifier.equals(ByteView(cga.modifier)));
    CHECK(parsed.subnet_prefix.equals(ByteView(cga.prefix)));
    CHECK_EQ(parsed.collision_count, 0);
    CHECK(parsed.public_key.equals(ByteView(cga.key_der)));
    CHECK(parsed.extensions.empty());
    CHECK(parsed.key_boundary_der_ok);
    CHECK_EQ(parsed.pad_length, 0);

    CgaVerificationInfo info;
    Result r = verifyCgaAddress(cga.source, parsed, CgaPolicy{}, testHashFn(), &info);
    CHECK_OK(r);
    CHECK_EQ(info.sec, 0);
    CHECK(info.leading_zero_bits_hash2 == 0);
}

static void test_cga_sec1_real_sha1_work() {
    // 真实 SHA-1 暴力搜索 Sec=1 (16 个 Hash2 前导零)，验证端用同一注入哈希。
    CgaFixture cga = makeCga(1, 1, true);
    ParsedPacket pp = parseWrapped(cga.cga_option);
    CgaVerificationInfo info;
    Result r = verifyCgaAddress(cga.source, pp.msg.options.cga.front(), CgaPolicy{},
                                testHashFn(), &info);
    CHECK_OK(r);
    CHECK_EQ(info.sec, 1);
    CHECK(info.leading_zero_bits_hash2 >= 16);
}

static void test_cga_collision_count_bounds() {
    CgaFixture cc2 = makeCga(0, 2, false, 2);
    ParsedPacket pp2 = parseWrapped(cc2.cga_option);
    CHECK_OK(verifyCgaAddress(cc2.source, pp2.msg.options.cga.front(), CgaPolicy{}, testHashFn()));

    CgaFixture cc3 = makeCga(0, 3, false, 3);
    ParsedPacket pp3 = parseWrapped(cc3.cga_option);
    Result r3 = verifyCgaAddress(cc3.source, pp3.msg.options.cga.front(), CgaPolicy{}, testHashFn());
    CHECK_ERR(r3, Error::CollisionCountTooHigh);

    // 线上把合法 CC=0 选项的 Collision Count 改成 3，应在哈希比对前被拒。
    CgaFixture cga = makeCga(0, 4);
    Bytes bad = cga.cga_option;
    bad[28] = 3;  // 选项内偏移：4 头 + 16 Modifier + 8 Prefix
    ParsedPacket pb = parseWrapped(bad);
    CHECK_ERR(verifyCgaAddress(cga.source, pb.msg.options.cga.front(), CgaPolicy{}, testHashFn()),
             Error::CollisionCountTooHigh);
}

static void test_cga_prefix_and_hash1_forgery() {
    CgaFixture cga = makeCga(0, 5);
    ParsedPacket pp = parseWrapped(cga.cga_option);

    Ipv6Address wrong_prefix = cga.source;
    wrong_prefix[0] ^= 0xFF;
    CHECK_ERR(verifyCgaAddress(wrong_prefix, pp.msg.options.cga.front(), CgaPolicy{}, testHashFn()),
             Error::PrefixMismatch);

    Ipv6Address wrong_iid_byte = cga.source;
    wrong_iid_byte[9] ^= 0x01;  // IID 第 2 字节，属于 Hash1 覆盖位
    CHECK_ERR(verifyCgaAddress(wrong_iid_byte, pp.msg.options.cga.front(), CgaPolicy{}, testHashFn()),
             Error::Hash1Mismatch);

    Ipv6Address wrong_iid_bit = cga.source;
    wrong_iid_bit[8] ^= 0x04;  // IID 首字节中未被忽略的哈希位
    CHECK_ERR(verifyCgaAddress(wrong_iid_bit, pp.msg.options.cga.front(), CgaPolicy{}, testHashFn()),
             Error::Hash1Mismatch);

    // 篡改 Modifier / 公钥都会使 Hash1 重建失败 (CGA 伪造)。
    Bytes bad_mod = cga.cga_option;
    bad_mod[4] ^= 0xFF;
    ParsedPacket ppm = parseWrapped(bad_mod);
    CHECK_ERR(verifyCgaAddress(cga.source, ppm.msg.options.cga.front(), CgaPolicy{}, testHashFn()),
             Error::Hash1Mismatch);

    Bytes bad_key = cga.cga_option;
    bad_key[31] ^= 0x01;  // DER SEQUENCE 内容首字节 (偏移 29 tag, 30 len, 31 content)
    ParsedPacket ppk = parseWrapped(bad_key);
    CHECK_ERR(verifyCgaAddress(cga.source, ppk.msg.options.cga.front(), CgaPolicy{}, testHashFn()),
             Error::Hash1Mismatch);
}

static void test_cga_ug_bits_ignored() {
    CgaFixture cga = makeCga(0, 6);
    ParsedPacket pp = parseWrapped(cga.cga_option);
    Ipv6Address with_ug = cga.source;
    with_ug[8] |= 0x03;  // 置 u/g 位，RFC 比对时忽略
    CHECK_OK(verifyCgaAddress(with_ug, pp.msg.options.cga.front(), CgaPolicy{}, testHashFn()));
}

static void test_cga_hash2_proof_and_sec_downgrade() {
    CgaFixture cga0 = makeCga(0, 7);
    ParsedPacket pp0 = parseWrapped(cga0.cga_option);

    // 把 Sec 位从 0 抬到 2 但不提供 32 个前导零的 Hash2 工作量 -> 伪造。
    Ipv6Address claim_sec2 = cga0.source;
    claim_sec2[8] = static_cast<std::uint8_t>((claim_sec2[8] & 0x1F) | (2 << 5));
    CHECK_ERR(verifyCgaAddress(claim_sec2, pp0.msg.options.cga.front(), CgaPolicy{}, testHashFn()),
             Error::Hash2ProofInvalid);

    // 真实 Sec=1 夹具在 min_sec=2 策略下被判定为 Sec 降级。
    CgaFixture cga1 = makeCga(1, 1, true);
    ParsedPacket pp1 = parseWrapped(cga1.cga_option);
    CgaPolicy strict_floor;
    strict_floor.min_sec = 2;
    CHECK_ERR(verifyCgaAddress(cga1.source, pp1.msg.options.cga.front(), strict_floor, testHashFn()),
             Error::SecDowngrade);

    CgaPolicy floor1;
    floor1.min_sec = 1;
    CHECK_OK(verifyCgaAddress(cga1.source, pp1.msg.options.cga.front(), floor1, testHashFn()));

    CgaPolicy floor2_for_sec0;
    floor2_for_sec0.min_sec = 1;
    CHECK_ERR(verifyCgaAddress(cga0.source, pp0.msg.options.cga.front(), floor2_for_sec0,
                               testHashFn()),
             Error::SecDowngrade);

    // 受控哈希：对 Hash2 输入返回带 32 个前导零的摘要，模拟 Sec=2 工作量证明。
    HashFunction scripted = [](ByteView d) -> Bytes {
        if (d.size() >= 25) {
            bool zero_prefix = true;
            for (std::size_t i = 16; i < 24; ++i)
                if (d[i] != 0) zero_prefix = false;
            if (zero_prefix) {
                Bytes dig(20, 0);
                dig[4] = 0x01;  // 前 4 字节全零 => 32 个前导零
                return dig;
            }
        }
        return Sha1::digestVec(d);
    };
    Ipv6Address sec2_src = cga0.source;
    sec2_src[8] = static_cast<std::uint8_t>((sec2_src[8] & 0x1F) | (2 << 5));
    CgaPolicy floor2;
    floor2.min_sec = 2;
    CgaVerificationInfo info2;
    CHECK_OK(verifyCgaAddress(sec2_src, pp0.msg.options.cga.front(), floor2, scripted, &info2));
    CHECK_EQ(info2.sec, 2);
    CHECK(info2.leading_zero_bits_hash2 >= 32);

    // 同一受控哈希只有 32 个零，却声称 Sec=3 (需 48) -> Hash2 证明失败。
    Ipv6Address sec3_src = cga0.source;
    sec3_src[8] = static_cast<std::uint8_t>((sec3_src[8] & 0x1F) | (3 << 5));
    CHECK_ERR(verifyCgaAddress(sec3_src, pp0.msg.options.cga.front(), CgaPolicy{}, scripted),
             Error::Hash2ProofInvalid);

    // 策略下限高于实际 Sec 时优先报 SecDowngrade。
    CgaPolicy floor3;
    floor3.min_sec = 3;
    CHECK_ERR(verifyCgaAddress(sec2_src, pp0.msg.options.cga.front(), floor3, scripted),
             Error::SecDowngrade);
}

static void test_parser_length_and_unknown_options() {
    CgaFixture cga = makeCga(0, 8);

    // 选项声明 4*8=32 字节但实际截断。
    Bytes truncated(16, 0);
    truncated[0] = icmp_type::ROUTER_ADVERTISEMENT;
    Bytes opt_head = {opt_type::CGA, 4, 0, 0, 0xAA};
    appendBytes(truncated, ByteView(opt_head));
    ParsedNdMessage pm;
    CHECK_ERR(parseNdMessage(ByteView(truncated), pm), Error::BadOptionLength);

    // Length=0 非法。
    Bytes zero_len = wrapRaWithOptions(Bytes{opt_type::NONCE, 0});
    ParsedNdMessage zm;
    CHECK_ERR(parseNdMessage(ByteView(zero_len), zm), Error::BadOptionLength);

    // 未知选项按 Length 跳过，已知选项仍可解析。
    Bytes opts = cga.cga_option;
    Bytes unknown(8, 0);
    unknown[0] = 99;
    unknown[1] = 1;
    appendBytes(opts, ByteView(unknown));
    Bytes wrapped = wrapRaWithOptions(opts);
    ParsedNdMessage msg = parseOrDie(wrapped);
    CHECK_EQ(msg.options.cga.size(), 1u);
    CHECK(msg.options.records.size() == 2u);
    CHECK(msg.options.records[1].type == 99);
    CHECK_EQ(msg.options.options_end, wrapped.size());

    // 非 ND 类型被拒绝。
    Bytes weird(8, 0);
    weird[0] = 99;
    ParsedNdMessage wm;
    CHECK_ERR(parseNdMessage(ByteView(weird), wm), Error::UnsupportedMessageType);
}

static void test_timestamp_guard_new_peer_window() {
    TimestampReplayGuard guard(TimestampPolicy{});
    Ipv6Address peer = addrOrDie("2001:db8::abcd");
    const uint64_t T = 1'000'000'000ULL;

    TimestampCheckResult ok = guard.check(peer, T, T + 1000);  // RD-TS=1000 ticks
    CHECK(ok.verdict == TimestampVerdict::NewPeerFresh);

    TimestampCheckResult future = guard.check(peer, T, T - 1000);
    // 同一 peer 已在上面的纯检查中未提交，仍是新邻居；负向偏差在窗口内。
    CHECK(future.verdict == TimestampVerdict::NewPeerFresh);

    const uint64_t delta = DEFAULT_TIMESTAMP_DELTA_TICKS;
    TimestampCheckResult stale_late = guard.check(peer, T, T + delta + 1);
    CHECK(stale_late.verdict == TimestampVerdict::NewPeerOutsideDelta);
    TimestampCheckResult stale_early = guard.check(peer, T, T - delta - 1);
    CHECK(stale_early.verdict == TimestampVerdict::NewPeerOutsideDelta);
    // 严格边界：恰好 ±Delta 不满足严格不等号。
    TimestampCheckResult edge = guard.check(peer, T, T + delta);
    CHECK(edge.verdict == TimestampVerdict::NewPeerOutsideDelta);
}

static void test_timestamp_guard_progression_and_replay() {
    TimestampPolicy policy;
    policy.drift_ppm = 0;  // 关闭漂移，便于精确边界分析
    policy.fuzz_ticks = 100;
    TimestampReplayGuard guard(policy);
    Ipv6Address peer = addrOrDie("2001:db8::1234");
    const uint64_t T = 5'000'000'000ULL;

    guard.commit(peer, T, T);

    // 正常前进：dTS=801, dRD=1000, 2*Fuzz=200 -> 801+200 > 1000 成立。
    TimestampCheckResult accepted = guard.check(peer, T + 801, T + 1000);
    CHECK(accepted.verdict == TimestampVerdict::KnownPeerAccepted);
    guard.commit(peer, T + 801, T + 1000);
    const PeerTiming* st = guard.state(peer);
    CHECK(st != nullptr && st->ts_last == T + 801 && st->rd_last == T + 1000);

    // 精确等式边界：dTS=800 -> 800+200 == 1000，RFC 严格 '>' 不成立。
    TimestampCheckResult boundary = guard.check(peer, T + 801 + 800, T + 1000 + 1000);
    CHECK(boundary.verdict == TimestampVerdict::DriftFuzzFailed);

    // 时间戳回退 10 秒：严格单调守卫拦截。
    TimestampCheckResult rollback = guard.check(peer, T + 801 - 10 * TS_TICKS_PER_SECOND,
                                                 T + 2000);
    CHECK(rollback.verdict == TimestampVerdict::TimestampRollback);

    // 原样重放 (TSnew == TSlast) 同样被拦截。
    TimestampCheckResult replay = guard.check(peer, T + 801, T + 5000);
    CHECK(replay.verdict == TimestampVerdict::TimestampRollback);

    // 到达时刻回退优先判定为 ArrivalRollback。
    TimestampCheckResult rdback = guard.check(peer, T + 10'000, T + 500);
    CHECK(rdback.verdict == TimestampVerdict::ArrivalRollback);
}

static void test_timestamp_guard_drift_defaults_and_independence() {
    TimestampReplayGuard guard(TimestampPolicy{});  // Delta=300s Fuzz=1s Drift=1%
    Ipv6Address a = addrOrDie("2001:db8::aaaa");
    Ipv6Address b = addrOrDie("2001:db8::bbbb");
    const uint64_t T = 100'000'000'000ULL;
    guard.commit(a, T, T);
    guard.commit(b, T, T);

    // 10 秒真实间隔、时间戳同步前进，漂移 1% 后仍远在 Fuzz 容差内。
    TimestampCheckResult ok = guard.check(a, T + 10 * TS_TICKS_PER_SECOND,
                                            T + 10 * TS_TICKS_PER_SECOND + 1234);
    CHECK(ok.verdict == TimestampVerdict::KnownPeerAccepted);

    // 时间戳几乎不前进而到达时刻推进 10 秒 -> 漂移/模糊不等式失败。
    TimestampCheckResult stuck = guard.check(a, T + 100, T + 10 * TS_TICKS_PER_SECOND);
    CHECK(stuck.verdict == TimestampVerdict::DriftFuzzFailed);

    // 邻居 b 的状态不受 a 影响。
    const PeerTiming* sb = guard.state(b);
    CHECK(sb != nullptr && sb->ts_last == T);
    CHECK_EQ(guard.peerCount(), 2u);
    guard.clear(a);
    CHECK(guard.state(a) == nullptr);
    CHECK(guard.state(b) != nullptr);

    // 关闭严格单调后，相等时间戳可通过漂移检查；commit 遵循 RFC 不更新。
    TimestampPolicy lenient;
    lenient.strict_monotonic_ts = false;
    TimestampReplayGuard lenient_guard(lenient);
    Ipv6Address c = addrOrDie("2001:db8::cccc");
    lenient_guard.commit(c, T, T);
    TimestampCheckResult eq = lenient_guard.check(c, T, T + 100);
    CHECK(eq.verdict == TimestampVerdict::KnownPeerAccepted);
    lenient_guard.commit(c, T, T + 100);
    const PeerTiming* sc = lenient_guard.state(c);
    CHECK(sc->ts_last == T);
    CHECK(sc->rd_last == T);
}

static void test_nonce_tracker_semantics() {
    NonceTracker tracker;
    Ipv6Address peer = addrOrDie("2001:db8::9999");
    Bytes n1 = deterministicBytes(1, 16);
    Bytes n2 = deterministicBytes(2, 16);
    tracker.expect(peer, ByteView(n1));
    CHECK_EQ(tracker.pendingCount(), 1u);
    CHECK(tracker.matches(peer, ByteView(n1)));
    CHECK(!tracker.matches(peer, ByteView(n2)));
    CHECK(tracker.consume(peer, ByteView(n1)));
    CHECK_EQ(tracker.pendingCount(), 0u);
    CHECK(!tracker.consume(peer, ByteView(n1)));  // 用后即焚
    tracker.expect(peer, ByteView(n2));
    tracker.reset();
    CHECK_EQ(tracker.pendingCount(), 0u);
}

static void test_validator_happy_ra_end_to_end() {
    CgaFixture cga = makeCga(0, 21);
    MsgSpec spec;
    spec.type = icmp_type::ROUTER_ADVERTISEMENT;
    spec.src = cga.source;
    spec.cga = &cga;
    BuiltMsg msg = buildMessage(spec);

    SendValidator validator(fakeCrypto(), SendPolicy{});
    uint64_t arrival = spec.ts_ticks + 100'000;
    Verdict verdict = verifyInput(validator, msg, spec, arrival);
    CHECK_OK(verdict.result);
    CHECK(verdict.cga_valid);
    CHECK_EQ(verdict.sec, 0);
    CHECK(verdict.key_hash_valid);
    CHECK(verdict.signature_valid);
    CHECK(verdict.nonce_ok);
    CHECK(verdict.timing_accepted);
    CHECK(validator.timing().state(cga.source) != nullptr);

    // 解析字段与输入一致。
    const ParsedNdMessage& pm = verdict.message;
    CHECK_EQ(pm.icmp_type, icmp_type::ROUTER_ADVERTISEMENT);
    CHECK_EQ(pm.options.cga.size(), 1u);
    CHECK_EQ(pm.options.rsa_signature.size(), 1u);
    CHECK_EQ(pm.options.timestamp.size(), 1u);
    CHECK_EQ(pm.options.nonce.size(), 1u);
    CHECK_EQ(pm.options.timestamp.front().whole_seconds, 1767225600ULL);
    CHECK(pm.options.nonce.front().nonce.equals(ByteView(spec.nonce)));

    // 校验器重建的规范化签名串必须与签名方使用的完全一致。
    std::vector<std::uint8_t> canon = buildSignedOctets(pm, spec.src, spec.dst);
    CHECK(canon == msg.signed_octets);
    // 签名串以 SEND CGA Message Type tag 开头。
    CHECK(ByteView(canon.data(), 16).equals(ByteView(SEND_CGA_MESSAGE_TAG)));
}

static void test_validator_solicited_na_nonce_pairing() {
    CgaFixture cga = makeCga(0, 22);
    Bytes solicited_nonce = bytesOf("solicit-nonce-xyz-0001");

    // 网关发出的 NS 携带 solicited_nonce；此处为等待 cga.source 的 NA
    // 登记一次性 Nonce (NS 的构造由 buildMessage 在其它用例覆盖)。
    NonceTracker tracker;
    tracker.expect(cga.source, ByteView(solicited_nonce));

    MsgSpec na_spec;
    na_spec.type = icmp_type::NEIGHBOR_ADVERTISEMENT;
    na_spec.src = cga.source;
    na_spec.dst = addrOrDie("2001:db8::a");
    na_spec.target = cga.source;
    na_spec.na_flags = 0x20;  // Solicited 标志
    na_spec.cga = &cga;
    na_spec.nonce = solicited_nonce;
    BuiltMsg na = buildMessage(na_spec);

    SendValidator validator(fakeCrypto(), SendPolicy{});
    Verdict ok = verifyInput(validator, na, na_spec, na_spec.ts_ticks + 50'000, &tracker);
    CHECK_OK(ok.result);
    CHECK_EQ(tracker.pendingCount(), 0u);  // Nonce 已消费

    // 重放同一 NA：Nonce 已用且时间戳重复 -> 拒绝。
    Verdict replay = verifyInput(validator, na, na_spec, na_spec.ts_ticks + 60'000, &tracker);
    CHECK_ERR(replay.result, Error::NonceMismatch);

    // Nonce 失配：登记 N1，报文携带 N2。
    NonceTracker tracker2;
    tracker2.expect(cga.source, ByteView(solicited_nonce));
    MsgSpec bad_nonce_spec = na_spec;
    bad_nonce_spec.nonce = bytesOf("different-nonce-aaaaaa");
    BuiltMsg bad_na = buildMessage(bad_nonce_spec);
    SendValidator validator2(fakeCrypto(), SendPolicy{});
    Verdict mismatch = verifyInput(validator2, bad_na, bad_nonce_spec,
                                    bad_nonce_spec.ts_ticks + 50'000, &tracker2);
    CHECK_ERR(mismatch.result, Error::NonceMismatch);
    CHECK_EQ(tracker2.pendingCount(), 1u);  // 失配不消费
    CHECK(validator2.timing().state(cga.source) == nullptr);  // 失败不提交状态

    // 显式 expected_nonce 路径。
    SendValidator validator3(fakeCrypto(), SendPolicy{});
    Verdict explicit_bad = verifyInput(validator3, na, na_spec, na_spec.ts_ticks + 50'000,
                                        nullptr, ByteView(bytesOf("expected-other-nonce")));
    CHECK_ERR(explicit_bad.result, Error::NonceMismatch);
    Verdict explicit_good = verifyInput(validator3, na, na_spec, na_spec.ts_ticks + 50'000,
                                        nullptr, ByteView(solicited_nonce));
    CHECK_OK(explicit_good.result);
}

static void test_validator_ns_and_unsolicited_na() {
    CgaFixture cga = makeCga(0, 27);

    // 请求型 NS (type 135) 全流水线通过，Target 地址被正确解析。
    MsgSpec ns;
    ns.type = icmp_type::NEIGHBOR_SOLICITATION;
    ns.src = cga.source;
    ns.dst = addrOrDie("ff02::1");
    ns.target = addrOrDie("2001:db8::dead:beef");
    ns.cga = &cga;
    ns.nonce = bytesOf("ns-nonce-0123456789abc");  // 22 字节
    BuiltMsg ns_msg = buildMessage(ns);
    SendValidator v_ns(fakeCrypto(), SendPolicy{});
    Verdict ns_v = verifyInput(v_ns, ns_msg, ns, ns.ts_ticks + 100'000);
    CHECK_OK(ns_v.result);
    CHECK_EQ(ns_v.message.icmp_type, icmp_type::NEIGHBOR_SOLICITATION);
    CHECK(ns_v.message.has_target);
    CHECK(ByteView(ns_v.message.target).equals(ByteView(ns.target)));

    // 非请求型 NA (R 标志，无 Solicitation Nonce 状态) 同样通过。
    MsgSpec na;
    na.type = icmp_type::NEIGHBOR_ADVERTISEMENT;
    na.src = cga.source;
    na.dst = addrOrDie("2001:db8::a");
    na.target = cga.source;
    na.na_flags = 0x80;  // Router flag，非请求通告
    na.cga = &cga;
    na.nonce = bytesOf("una-nonce-0123456789abc");  // 22 字节
    BuiltMsg na_msg = buildMessage(na);
    SendValidator v_na(fakeCrypto(), SendPolicy{});
    Verdict na_v = verifyInput(v_na, na_msg, na, na.ts_ticks + 100'000);
    CHECK_OK(na_v.result);
    CHECK_EQ(na_v.message.icmp_type, icmp_type::NEIGHBOR_ADVERTISEMENT);
    CHECK_EQ(na_v.message.na_flags, 0x80);
}

static void test_validator_replay_and_rollback() {
    CgaFixture cga = makeCga(0, 23);
    MsgSpec spec;
    spec.src = cga.source;
    spec.cga = &cga;
    BuiltMsg msg = buildMessage(spec);

    SendValidator validator(fakeCrypto(), SendPolicy{});
    uint64_t arrival1 = spec.ts_ticks + 100'000;
    CHECK_OK(verifyInput(validator, msg, spec, arrival1).result);

    // 重放同一报文 (1 秒后到达) -> 时间戳单调守卫拦截。
    Verdict replay = verifyInput(validator, msg, spec, arrival1 + TS_TICKS_PER_SECOND);
    CHECK_ERR(replay.result, Error::TimestampReplay);

    // 时间戳回退 10 秒的新报文 (签名合法) -> 拦截。
    MsgSpec old_spec = spec;
    old_spec.ts_ticks = spec.ts_ticks - 10 * TS_TICKS_PER_SECOND;
    old_spec.nonce = bytesOf("ra-nonce-rollback-0001");
    BuiltMsg old_msg = buildMessage(old_spec);
    Verdict rollback = verifyInput(validator, old_msg, old_spec,
                                    arrival1 + 2 * TS_TICKS_PER_SECOND);
    CHECK_ERR(rollback.result, Error::TimestampReplay);

    // 合法前进的第二条 RA 被接受并更新 TSlast/RDlast。
    MsgSpec new_spec = spec;
    new_spec.ts_ticks = spec.ts_ticks + 5 * TS_TICKS_PER_SECOND;
    new_spec.nonce = bytesOf("ra-nonce-forward-00001");
    BuiltMsg new_msg = buildMessage(new_spec);
    Verdict forward = verifyInput(validator, new_msg, new_spec,
                                    arrival1 + 5 * TS_TICKS_PER_SECOND + 1000);
    CHECK_OK(forward.result);
    const PeerTiming* st = validator.timing().state(cga.source);
    CHECK(st != nullptr && st->ts_last == new_spec.ts_ticks);
}

static void test_validator_stripped_and_tampered_options() {
    CgaFixture cga = makeCga(0, 24);
    MsgSpec spec;
    spec.src = cga.source;
    spec.cga = &cga;
    BuiltMsg msg = buildMessage(spec);

    // 1) 构造时就不带签名选项的伪造通告。
    MsgSpec unsigned_spec = spec;
    unsigned_spec.with_signature = false;
    BuiltMsg unsigned_msg = buildMessage(unsigned_spec);
    SendValidator v1(fakeCrypto(), SendPolicy{});
    CHECK_ERR(verifyInput(v1, unsigned_msg, unsigned_spec,
                           unsigned_spec.ts_ticks + 100'000).result,
             Error::MissingSignatureOption);

    // 2) 从真实签名报文中物理剥离 RSA Signature 选项。
    ParsedNdMessage parsed = parseOrDie(msg.packet);
    const OptionRecord* rsa_rec = findOption(parsed, opt_type::RSA_SIGNATURE);
    CHECK(rsa_rec != nullptr);
    Bytes stripped = msg.packet;
    stripped.erase(stripped.begin() + static_cast<long>(rsa_rec->offset),
                   stripped.begin() + static_cast<long>(rsa_rec->offset + rsa_rec->total_bytes));
    SendValidator v2(fakeCrypto(), SendPolicy{});
    VerifyInput in;
    in.packet = ByteView(stripped);
    in.source = spec.src;
    in.destination = spec.dst;
    in.arrival_ticks = spec.ts_ticks + 100'000;
    CHECK_ERR(v2.verify(in).result, Error::MissingSignatureOption);

    // 3) 剥离 CGA 选项 -> MissingCgaOption。
    const OptionRecord* cga_rec = findOption(parsed, opt_type::CGA);
    Bytes no_cga = msg.packet;
    no_cga.erase(no_cga.begin() + static_cast<long>(cga_rec->offset),
                 no_cga.begin() + static_cast<long>(cga_rec->offset + cga_rec->total_bytes));
    SendValidator v3(fakeCrypto(), SendPolicy{});
    VerifyInput in3;
    in3.packet = ByteView(no_cga);
    in3.source = spec.src;
    in3.destination = spec.dst;
    in3.arrival_ticks = spec.ts_ticks + 100'000;
    CHECK_ERR(v3.verify(in3).result, Error::MissingCgaOption);

    // 4) 篡改签名字节 -> SignatureInvalid。
    Bytes bad_sig = msg.packet;
    bad_sig[rsa_rec->offset + 20 + 3] ^= 0xFF;
    SendValidator v4(fakeCrypto(), SendPolicy{});
    VerifyInput in4;
    in4.packet = ByteView(bad_sig);
    in4.source = spec.src;
    in4.destination = spec.dst;
    in4.arrival_ticks = spec.ts_ticks + 100'000;
    CHECK_ERR(v4.verify(in4).result, Error::SignatureInvalid);

    // 5) 篡改签名覆盖范围内的 Timestamp 字节 -> 规范化签名失配。
    const OptionRecord* ts_rec = findOption(parsed, opt_type::TIMESTAMP);
    CHECK(ts_rec != nullptr);
    Bytes bad_ts = msg.packet;
    bad_ts[ts_rec->offset + 4] ^= 0x01;  // Timestamp 高字节 (整秒)
    SendValidator v5(fakeCrypto(), SendPolicy{});
    VerifyInput in5;
    in5.packet = ByteView(bad_ts);
    in5.source = spec.src;
    in5.destination = spec.dst;
    in5.arrival_ticks = spec.ts_ticks + 100'000;
    CHECK_ERR(v5.verify(in5).result, Error::SignatureInvalid);

    // 6) 篡改 Key Hash -> KeyHashMismatch (密钥绑定断裂)。
    Bytes bad_keyhash = msg.packet;
    bad_keyhash[rsa_rec->offset + 4] ^= 0xFF;
    SendValidator v6(fakeCrypto(), SendPolicy{});
    VerifyInput in6;
    in6.packet = ByteView(bad_keyhash);
    in6.source = spec.src;
    in6.destination = spec.dst;
    in6.arrival_ticks = spec.ts_ticks + 100'000;
    CHECK_ERR(v6.verify(in6).result, Error::KeyHashMismatch);

    // 7) 验签回调恒失败 -> SignatureInvalid (模拟密钥不匹配/伪造签名)。
    CryptoCallbacks bad_crypto = fakeCrypto();
    bad_crypto.verify_signature = [](ByteView, ByteView, ByteView) { return false; };
    SendValidator v7(bad_crypto, SendPolicy{});
    CHECK_ERR(verifyInput(v7, msg, spec, spec.ts_ticks + 100'000).result,
             Error::SignatureInvalid);

    // 8) 缺少 Timestamp 选项 -> MissingTimestampOption。
    MsgSpec no_ts_spec = spec;
    no_ts_spec.with_timestamp = false;
    BuiltMsg no_ts = buildMessage(no_ts_spec);
    SendValidator v8(fakeCrypto(), SendPolicy{});
    CHECK_ERR(verifyInput(v8, no_ts, no_ts_spec, no_ts_spec.ts_ticks + 100'000).result,
             Error::MissingTimestampOption);
}

static void test_validator_option_order_policy() {
    CgaFixture cga = makeCga(0, 25);

    // 类型序号顺序 CGA(11)->RSA(12)->Timestamp(13)->Nonce(14)：默认宽松策略可验。
    MsgSpec ordered;
    ordered.src = cga.source;
    ordered.cga = &cga;
    ordered.recommended_order = false;
    BuiltMsg msg = buildMessage(ordered);
    SendValidator lenient(fakeCrypto(), SendPolicy{});
    CHECK_OK(verifyInput(lenient, msg, ordered, ordered.ts_ticks + 100'000).result);

    SendPolicy strict_policy;
    strict_policy.enforce_option_order = true;
    SendValidator strict(fakeCrypto(), strict_policy);
    CHECK_ERR(verifyInput(strict, msg, ordered, ordered.ts_ticks + 100'000).result,
             Error::OptionOrderViolation);

    // 推荐次序 CGA->Nonce->Timestamp->RSA 在严格策略下通过。
    MsgSpec recommended;
    recommended.src = cga.source;
    recommended.cga = &cga;
    recommended.recommended_order = true;
    BuiltMsg rec_msg = buildMessage(recommended);
    SendValidator strict2(fakeCrypto(), strict_policy);
    CHECK_OK(verifyInput(strict2, rec_msg, recommended, recommended.ts_ticks + 100'000).result);
}

static void test_validator_type_policy_and_checksum() {
    // ICMPv6 校验和工具：置零计算 -> 回填 -> 再计算为 0。
    Ipv6Address src = addrOrDie("2001:db8::1");
    Ipv6Address dst = addrOrDie("ff02::1");
    Bytes icmp(24, 0);
    icmp[0] = icmp_type::ROUTER_ADVERTISEMENT;
    icmp[4] = 64;
    std::uint16_t ck = icmpv6Checksum(src, dst, ByteView(icmp));
    storeBe16(icmp.data() + 2, ck);
    CHECK(icmpv6Checksum(src, dst, ByteView(icmp)) == 0);
    CHECK(ck != 0);

    // 非允许类型直接拒绝。
    Bytes weird(8, 0);
    weird[0] = 99;
    SendValidator validator(fakeCrypto(), SendPolicy{});
    VerifyInput in;
    in.packet = ByteView(weird);
    in.source = src;
    in.destination = dst;
    in.arrival_ticks = 123;
    CHECK_ERR(validator.verify(in).result, Error::UnsupportedMessageType);

    // 回调缺失时给出明确错误而非崩溃。
    CgaFixture cga = makeCga(0, 26);
    MsgSpec spec;
    spec.src = cga.source;
    spec.cga = &cga;
    BuiltMsg msg = buildMessage(spec);
    SendValidator no_hash(CryptoCallbacks{}, SendPolicy{});
    CHECK_ERR(verifyInput(no_hash, msg, spec, spec.ts_ticks + 100'000).result,
             Error::HashCallbackMissing);
}

// 外部预言向量：由 Node.js crypto (独立 SHA-1 实现) 按 RFC 3972 流程
// 暴力搜索 Sec=1 Modifier 后生成的真实 CGA 选项与源地址。
static void test_external_oracle_cga_vector() {
    const std::string opt_hex =
        "0b0700000000000000000000000000000000553e"
        "20010db80000000000301953454e442d544553542d5055424c49432d4b4559"
        "2d30303031";
    const std::string src_hex = "20010db800000000284fc7da6a349da7";

    Bytes option = hexToBytes(opt_hex);
    Bytes src_bytes = hexToBytes(src_hex);
    CHECK_EQ(option.size(), 56u);
    CHECK_EQ(src_bytes.size(), 16u);
    Ipv6Address source{};
    std::copy(src_bytes.begin(), src_bytes.end(), source.begin());

    ParsedPacket pp = parseWrapped(option);
    CHECK_EQ(pp.msg.options.cga.size(), 1u);
    const CgaOption& cga = pp.msg.options.cga.front();
    CHECK_EQ(cga.collision_count, 0);
    CHECK_EQ(cga.pad_length, 0);
    CHECK_EQ(cga.modifier.size(), 16u);
    CHECK_EQ(cga.public_key.size(), 27u);  // 30 19 + 25 字节密钥内容

    CgaVerificationInfo info;
    Result r = verifyCgaAddress(source, cga, CgaPolicy{}, testHashFn(), &info);
    CHECK_OK(r);
    CHECK_EQ(info.sec, 1);
    CHECK(info.leading_zero_bits_hash2 >= 16);

    // 提高策略下限到 2 时，该外部 Sec=1 向量必须被降级策略拒绝。
    CgaPolicy floor2;
    floor2.min_sec = 2;
    CHECK_ERR(verifyCgaAddress(source, cga, floor2, testHashFn()), Error::SecDowngrade);
}

int main() {
    std::printf("SEND/CGA library unit tests\n");
    RUN_TEST(test_sha1_known_answers);
    RUN_TEST(test_byte_view_and_ipv6);
    RUN_TEST(test_timestamp_nonce_codec);
    RUN_TEST(test_cga_valid_sec0_and_fields);
    RUN_TEST(test_cga_sec1_real_sha1_work);
    RUN_TEST(test_cga_collision_count_bounds);
    RUN_TEST(test_cga_prefix_and_hash1_forgery);
    RUN_TEST(test_cga_ug_bits_ignored);
    RUN_TEST(test_cga_hash2_proof_and_sec_downgrade);
    RUN_TEST(test_parser_length_and_unknown_options);
    RUN_TEST(test_timestamp_guard_new_peer_window);
    RUN_TEST(test_timestamp_guard_progression_and_replay);
    RUN_TEST(test_timestamp_guard_drift_defaults_and_independence);
    RUN_TEST(test_nonce_tracker_semantics);
    RUN_TEST(test_validator_happy_ra_end_to_end);
    RUN_TEST(test_validator_solicited_na_nonce_pairing);
    RUN_TEST(test_validator_ns_and_unsolicited_na);
    RUN_TEST(test_validator_replay_and_rollback);
    RUN_TEST(test_validator_stripped_and_tampered_options);
    RUN_TEST(test_validator_option_order_policy);
    RUN_TEST(test_validator_type_policy_and_checksum);
    RUN_TEST(test_external_oracle_cga_vector);

    std::printf("\n==== %d cases, %d checks, %d failures ====\n", g_cases, g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
