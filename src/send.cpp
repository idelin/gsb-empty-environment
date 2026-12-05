// send/send.cpp — SEND/CGA 校验库实现 (C++17, 零外部依赖)。

#include "send/send.hpp"

#include <algorithm>
#include <cstring>
#include <exception>

namespace send {

// ---------------------------------------------------------------------------
// ByteView / 编解码
// ---------------------------------------------------------------------------

bool ByteView::equals(ByteView other) const noexcept {
    if (size_ != other.size_) return false;
    if (size_ == 0) return true;
    return std::memcmp(data_, other.data_, size_) == 0;
}

std::uint16_t loadBe16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t loadBe32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

std::uint64_t loadBe64(const std::uint8_t* p) noexcept {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
    return v;
}

void storeBe16(std::uint8_t* p, std::uint16_t v) noexcept {
    p[0] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
    p[1] = static_cast<std::uint8_t>(v & 0xFF);
}

void storeBe32(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
    p[1] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
    p[2] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
    p[3] = static_cast<std::uint8_t>(v & 0xFF);
}

void storeBe64(std::uint8_t* p, std::uint64_t v) noexcept {
    for (int i = 7; i >= 0; --i) {
        p[i] = static_cast<std::uint8_t>(v & 0xFF);
        v >>= 8;
    }
}

void appendBe16(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
}

void appendBe32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
}

void appendBe64(std::vector<std::uint8_t>& out, std::uint64_t v) {
    for (int i = 7; i >= 0; --i) out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
}

bool constantTimeEqual(ByteView a, ByteView b) noexcept {
    if (a.size() != b.size()) return false;
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) diff |= static_cast<std::uint8_t>(a[i] ^ b[i]);
    return diff == 0;
}

// ---------------------------------------------------------------------------
// IPv6 文本解析 / 格式化
// ---------------------------------------------------------------------------

namespace {

int hexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parseIpv4Tail(const std::string& s, std::size_t pos, Ipv6Address& out, std::size_t& outGroups) {
    // 解析形如 a.b.c.d 的 IPv4 尾部，写入 out 的第 outGroups/2? 调用方按组处理。
    std::array<std::uint8_t, 4> octets{};
    std::size_t idx = 0;
    std::size_t i = pos;
    for (int o = 0; o < 4; ++o) {
        unsigned value = 0;
        int digits = 0;
        while (i < s.size() && s[i] != '.' && digits < 3) {
            int d = hexNibble(s[i]);  // 十进制数字同样落在 0..9
            if (d < 0 || d > 9) return false;
            value = value * 10 + static_cast<unsigned>(d);
            ++digits;
            ++i;
        }
        if (digits == 0 || value > 255) return false;
        octets[o] = static_cast<std::uint8_t>(value);
        if (o < 3) {
            if (i >= s.size() || s[i] != '.') return false;
            ++i;
        }
    }
    if (i != s.size()) return false;
    // IPv4 映射占 2 个 16-bit 组，放在 16 字节地址的末尾。
    out[12] = octets[0];
    out[13] = octets[1];
    out[14] = octets[2];
    out[15] = octets[3];
    outGroups = 2;  // 占用末尾两个组
    (void)idx;
    return true;
}

}  // namespace

bool parseIpv6Address(const std::string& text, Ipv6Address& out) {
    out.fill(0);
    if (text.empty()) return false;

    std::string s = text;
    // 去除可能的 zone id (%eth0)。
    std::size_t pct = s.find('%');
    if (pct != std::string::npos) s.erase(pct);

    bool hasV4Tail = s.find('.') != std::string::npos;

    std::vector<std::uint16_t> groups;
    std::size_t v4Groups = 0;

    std::size_t dbl = s.find("::");
    if (dbl != std::string::npos) {
        if (s.find("::", dbl + 2) != std::string::npos) return false;  // 只能有一个 ::
        std::string left = s.substr(0, dbl);
        std::string right = s.substr(dbl + 2);

        auto parseGroups = [&](const std::string& part, std::vector<std::uint16_t>& gs) -> bool {
            if (part.empty()) return true;
            std::size_t start = 0;
            while (start <= part.size()) {
                std::size_t colon = part.find(':', start);
                std::string token = (colon == std::string::npos) ? part.substr(start)
                                                                  : part.substr(start, colon - start);
                if (token.find('.') != std::string::npos) {
                    Ipv6Address v4{};
                    std::size_t g = 0;
                    if (!parseIpv4Tail(token, 0, v4, g)) return false;
                    gs.push_back(static_cast<std::uint16_t>((v4[12] << 8) | v4[13]));
                    gs.push_back(static_cast<std::uint16_t>((v4[14] << 8) | v4[15]));
                    return true;  // IPv4 只能出现在最尾部
                }
                if (token.empty() || token.size() > 4) return false;
                unsigned value = 0;
                for (char c : token) {
                    int n = hexNibble(c);
                    if (n < 0) return false;
                    value = (value << 4) | static_cast<unsigned>(n);
                }
                if (value > 0xFFFF) return false;
                gs.push_back(static_cast<std::uint16_t>(value));
                if (colon == std::string::npos) break;
                start = colon + 1;
            }
            return true;
        };

        std::vector<std::uint16_t> leftGroups, rightGroups;
        if (!parseGroups(left, leftGroups)) return false;
        if (!parseGroups(right, rightGroups)) return false;

        std::size_t total = leftGroups.size() + rightGroups.size();
        if (hasV4Tail) total += 0;  // v4 已作为两个组解析
        if (total > 7) return false;
        std::size_t fill = 8 - total;
        groups = leftGroups;
        groups.insert(groups.end(), fill, 0);
        groups.insert(groups.end(), rightGroups.begin(), rightGroups.end());
    } else {
        // 无压缩：必须是 8 个组 (或 6 组 + IPv4)。
        std::size_t start = 0;
        while (start < s.size()) {
            std::size_t colon = s.find(':', start);
            std::string token = (colon == std::string::npos) ? s.substr(start)
                                                              : s.substr(start, colon - start);
            if (token.find('.') != std::string::npos) {
                Ipv6Address v4{};
                std::size_t g = 0;
                if (!parseIpv4Tail(token, 0, v4, g)) return false;
                groups.push_back(static_cast<std::uint16_t>((v4[12] << 8) | v4[13]));
                groups.push_back(static_cast<std::uint16_t>((v4[14] << 8) | v4[15]));
                break;
            }
            if (token.empty() || token.size() > 4) return false;
            unsigned value = 0;
            for (char c : token) {
                int n = hexNibble(c);
                if (n < 0) return false;
                value = (value << 4) | static_cast<unsigned>(n);
            }
            groups.push_back(static_cast<std::uint16_t>(value));
            if (colon == std::string::npos) break;
            start = colon + 1;
        }
        if (groups.size() != 8) return false;
    }

    if (groups.size() != 8) return false;
    for (std::size_t i = 0; i < 8; ++i) {
        out[i * 2] = static_cast<std::uint8_t>((groups[i] >> 8) & 0xFF);
        out[i * 2 + 1] = static_cast<std::uint8_t>(groups[i] & 0xFF);
    }
    (void)v4Groups;
    return true;
}

std::string ipv6ToString(const Ipv6Address& addr) {
    std::array<std::uint16_t, 8> g{};
    for (int i = 0; i < 8; ++i) g[i] = loadBe16(addr.data() + i * 2);

    // 找最长的连续零段 (长度 >= 2) 用于压缩。
    int bestStart = -1, bestLen = 0, curStart = 0, curLen = 0;
    for (int i = 0; i < 8; ++i) {
        if (g[i] == 0) {
            if (curLen == 0) curStart = i;
            ++curLen;
            if (curLen > bestLen) {
                bestLen = curLen;
                bestStart = curStart;
            }
        } else {
            curLen = 0;
        }
    }
    if (bestLen < 2) {
        char buf[64];
        int n = std::snprintf(buf, sizeof(buf), "%04x:%04x:%04x:%04x:%04x:%04x:%04x:%04x",
                              g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7]);
        return std::string(buf, static_cast<std::size_t>(n > 0 ? n : 0));
    }

    std::string s;
    for (int i = 0; i < 8; ++i) {
        if (i == bestStart) {
            s += "::";
            i += bestLen - 1;
            if (i == 7) break;
            continue;
        }
        char buf[8];
        int n = std::snprintf(buf, sizeof(buf), "%x", g[i]);
        s.append(buf, static_cast<std::size_t>(n));
        if (i < 7 && !(i + 1 == bestStart)) s.push_back(':');
    }
    // 处理 "::" 位于末尾时尾部冒号。
    if (bestStart + bestLen == 8 && !s.empty() && s.back() != ':') s.push_back(':');
    return s;
}

// ---------------------------------------------------------------------------
// 时间戳换算 / 错误码
// ---------------------------------------------------------------------------

std::uint64_t tsTicksFromParts(std::uint64_t wholeSeconds, std::uint16_t fraction16) noexcept {
    return (wholeSeconds << 16) | static_cast<std::uint64_t>(fraction16);
}

std::uint64_t secondsToTsTicks(std::uint64_t seconds) noexcept { return seconds * TS_TICKS_PER_SECOND; }

Result Result::success() { return Result{Error::Ok, {}}; }

Result Result::failure(Error code, std::string detail) {
    return Result{code, std::move(detail)};
}

const char* errorName(Error code) noexcept {
    switch (code) {
        case Error::Ok: return "Ok";
        case Error::TruncatedPacket: return "TruncatedPacket";
        case Error::BadOptionLength: return "BadOptionLength";
        case Error::UnsupportedMessageType: return "UnsupportedMessageType";
        case Error::DuplicateOption: return "DuplicateOption";
        case Error::MissingCgaOption: return "MissingCgaOption";
        case Error::MissingSignatureOption: return "MissingSignatureOption";
        case Error::MissingTimestampOption: return "MissingTimestampOption";
        case Error::MissingNonceOption: return "MissingNonceOption";
        case Error::BadCgaOption: return "BadCgaOption";
        case Error::CollisionCountTooHigh: return "CollisionCountTooHigh";
        case Error::PrefixMismatch: return "PrefixMismatch";
        case Error::Hash1Mismatch: return "Hash1Mismatch";
        case Error::SecDowngrade: return "SecDowngrade";
        case Error::Hash2ProofInvalid: return "Hash2ProofInvalid";
        case Error::HashDigestTooShort: return "HashDigestTooShort";
        case Error::HashCallbackMissing: return "HashCallbackMissing";
        case Error::HashCallbackFailed: return "HashCallbackFailed";
        case Error::KeyHashMismatch: return "KeyHashMismatch";
        case Error::SignatureCallbackMissing: return "SignatureCallbackMissing";
        case Error::SignatureInvalid: return "SignatureInvalid";
        case Error::SignatureCallbackFailed: return "SignatureCallbackFailed";
        case Error::BadTimestampOption: return "BadTimestampOption";
        case Error::TimestampStale: return "TimestampStale";
        case Error::TimestampReplay: return "TimestampReplay";
        case Error::ArrivalRollback: return "ArrivalRollback";
        case Error::TimestampDrift: return "TimestampDrift";
        case Error::BadNonceOption: return "BadNonceOption";
        case Error::NonceMismatch: return "NonceMismatch";
        case Error::OptionOrderViolation: return "OptionOrderViolation";
        case Error::InvalidArgument: return "InvalidArgument";
        case Error::CallbackException: return "CallbackException";
        case Error::InternalError: return "InternalError";
    }
    return "UnknownError";
}

// ---------------------------------------------------------------------------
// 极简 DER TLV 长度解析 (仅用于切分 CGA 公钥字段的自界定 DER 呈现)
// ---------------------------------------------------------------------------

namespace {

// 返回第一个 DER TLV 的总长度 (tag+length+value)；失败返回 false。
bool derTlvTotalLength(ByteView v, std::size_t& total) {
    if (v.size() < 2) return false;
    std::uint8_t firstLen = v[1];
    std::size_t headerLen = 2;
    std::size_t contentLen = 0;
    if ((firstLen & 0x80) == 0) {
        contentLen = firstLen;
    } else {
        std::size_t n = static_cast<std::size_t>(firstLen & 0x7F);
        if (n == 0 || n > 4 || 2 + n > v.size()) return false;
        for (std::size_t i = 0; i < n; ++i) {
            contentLen = (contentLen << 8) | v[2 + i];
        }
        headerLen = 2 + n;
    }
    if (contentLen > v.size() - headerLen) return false;
    total = headerLen + contentLen;
    return true;
}

std::vector<std::uint8_t> align8(const std::vector<std::uint8_t>& body) {
    std::vector<std::uint8_t> out = body;
    while (out.size() % 8 != 0) out.push_back(0);
    return out;
}

void copyViewInto(std::vector<std::uint8_t>& out, ByteView v) {
    out.insert(out.end(), v.begin(), v.end());
}

}  // namespace

// ---------------------------------------------------------------------------
// 报文解析
// ---------------------------------------------------------------------------

Result parseNdMessage(ByteView packet, ParsedNdMessage& out) {
    out = ParsedNdMessage{};
    out.packet = packet;

    if (packet.size() < 4) {
        return Result::failure(Error::TruncatedPacket, "ICMPv6 header requires 4 octets");
    }

    out.icmp_type = packet[0];
    out.icmp_code = packet[1];
    out.icmp_checksum = loadBe16(packet.data() + 2);

    std::size_t options_start = 0;
    switch (out.icmp_type) {
        case icmp_type::ROUTER_SOLICITATION:
            options_start = 8;  // ICMP 头 4 + Reserved 4
            break;
        case icmp_type::ROUTER_ADVERTISEMENT:
            options_start = 16;  // ICMP 头 4 + RA 固定字段 12
            break;
        case icmp_type::NEIGHBOR_SOLICITATION:
        case icmp_type::NEIGHBOR_ADVERTISEMENT:
            options_start = 24;  // ICMP 头 4 + Reserved/Flags 4 + Target 16
            break;
        case icmp_type::REDIRECT:
            options_start = 40;  // ICMP 头 4 + Reserved 4 + Target 16 + Dest 16
            break;
        default:
            return Result::failure(Error::UnsupportedMessageType,
                                   "ICMPv6 type " + std::to_string(out.icmp_type) +
                                       " is not an SEND ND message");
    }

    if (packet.size() < options_start) {
        return Result::failure(Error::TruncatedPacket, "NDP fixed header truncated");
    }

    out.options_start = options_start;
    out.ndp_header = packet.subspan(4, options_start - 4);
    out.options.options_start = options_start;

    if (out.icmp_type == icmp_type::NEIGHBOR_SOLICITATION ||
        out.icmp_type == icmp_type::NEIGHBOR_ADVERTISEMENT) {
        out.has_target = true;
        for (int i = 0; i < 16; ++i) out.target[i] = packet[8 + i];
        out.na_flags = packet[4];
        out.message_flags = packet[4];
    } else if (out.icmp_type == icmp_type::ROUTER_ADVERTISEMENT) {
        out.message_flags = packet[4];  // Cur Hop Limit
        out.ra_flags = packet[5];       // M/O/H/Prf
    }

    std::size_t pos = options_start;
    while (pos < packet.size()) {
        if (packet.size() - pos < 2) {
            return Result::failure(Error::TruncatedPacket, "option header truncated");
        }
        const std::uint8_t option_type = packet[pos];
        const std::uint8_t length_units = packet[pos + 1];
        if (length_units == 0) {
            return Result::failure(Error::BadOptionLength,
                                   "option type " + std::to_string(option_type) + " has Length 0");
        }
        const std::size_t total = static_cast<std::size_t>(length_units) * 8;
        if (pos + total > packet.size()) {
            return Result::failure(Error::BadOptionLength,
                                   "option type " + std::to_string(option_type) +
                                       " Length*8 overruns packet");
        }

        const ByteView opt(packet.data() + pos, total);
        out.options.records.push_back(OptionRecord{option_type, length_units, pos, total});

        switch (option_type) {
            case opt_type::CGA: {
                if (opt.size() < 29) {
                    return Result::failure(Error::BadCgaOption, "CGA option shorter than fixed fields");
                }
                CgaOption cga;
                cga.raw = opt;
                cga.option_offset = pos;
                cga.length_units = opt[1];
                cga.pad_length = opt[2];
                cga.reserved = opt[3];

                if (cga.pad_length > opt.size() - 4) {
                    return Result::failure(Error::BadCgaOption, "CGA Pad Length exceeds option");
                }
                const std::size_t params_len = opt.size() - 4 - cga.pad_length;
                if (params_len < 26) {  // 25 固定字节 + 至少 1 字节公钥
                    return Result::failure(Error::BadCgaOption, "CGA Parameters too short");
                }

                cga.cga_parameters = opt.subspan(4, params_len);
                cga.modifier = cga.cga_parameters.subspan(0, 16);
                cga.subnet_prefix = cga.cga_parameters.subspan(16, 8);
                cga.collision_count = cga.cga_parameters[24];

                ByteView key_ext = cga.cga_parameters.subspan(25);
                std::size_t der_total = 0;
                if (derTlvTotalLength(key_ext, der_total) && der_total <= key_ext.size()) {
                    cga.public_key = key_ext.subspan(0, der_total);
                    cga.extensions = key_ext.subspan(der_total);
                    cga.key_boundary_der_ok = true;
                } else {
                    // 兼容非 DER 呈现：把剩余整体视作公钥，扩展为空。
                    cga.public_key = key_ext;
                    cga.extensions = ByteView();
                    cga.key_boundary_der_ok = false;
                }
                cga.padding = opt.subspan(4 + params_len, cga.pad_length);
                out.options.cga.push_back(std::move(cga));
                break;
            }

            case opt_type::RSA_SIGNATURE: {
                if (opt.size() < 20) {
                    return Result::failure(Error::BadOptionLength, "RSA Signature option too short");
                }
                RsaSignatureOption sig;
                sig.raw = opt;
                sig.option_offset = pos;
                sig.length_units = opt[1];
                sig.reserved = loadBe16(opt.data() + 2);
                sig.key_hash = opt.subspan(4, 16);
                sig.signature_field = opt.subspan(20);
                out.options.rsa_signature.push_back(std::move(sig));
                break;
            }

            case opt_type::TIMESTAMP: {
                if (opt.size() < 12) {
                    return Result::failure(Error::BadTimestampOption, "Timestamp option too short");
                }
                TimestampOption ts;
                ts.raw = opt;
                ts.option_offset = pos;
                ts.length_units = opt[1];
                ts.reserved = loadBe16(opt.data() + 2);
                ts.raw_value = loadBe64(opt.data() + 4);
                // 64 位时间戳 = 高 48 位整秒 (位 63..16) ‖ 低 16 位小数秒。
                ts.whole_seconds = ts.raw_value >> 16;
                ts.fraction16 = static_cast<std::uint16_t>(ts.raw_value & 0xFFFFu);
                ts.ticks = ts.raw_value;
                out.options.timestamp.push_back(std::move(ts));
                break;
            }

            case opt_type::NONCE: {
                if (opt.size() < 3) {
                    return Result::failure(Error::BadNonceOption, "Nonce option has no value");
                }
                NonceOption nonce;
                nonce.raw = opt;
                nonce.option_offset = pos;
                nonce.length_units = opt[1];
                nonce.nonce = opt.subspan(2);
                out.options.nonce.push_back(std::move(nonce));
                break;
            }

            default:
                break;  // 未知选项按 Length 跳过，保持前向兼容
        }

        pos += total;
    }

    out.options.options_end = pos;
    return Result::success();
}

// ---------------------------------------------------------------------------
// 选项编码
// ---------------------------------------------------------------------------

std::vector<std::uint8_t> encodeCgaOption(ByteView modifier16, ByteView subnetPrefix8,
                                           std::uint8_t collisionCount, ByteView publicKey,
                                           ByteView extensions) {
    if (modifier16.size() != 16 || subnetPrefix8.size() != 8 || publicKey.empty()) return {};

    std::vector<std::uint8_t> body;
    body.reserve(4 + 16 + 8 + 1 + publicKey.size() + extensions.size());
    body.push_back(opt_type::CGA);
    body.push_back(0);  // Length 稍后回填
    body.push_back(0);   // Pad Length 稍后回填
    body.push_back(0);   // Reserved
    copyViewInto(body, modifier16);
    copyViewInto(body, subnetPrefix8);
    body.push_back(collisionCount);
    copyViewInto(body, publicKey);
    copyViewInto(body, extensions);

    std::size_t pad = (8 - (body.size() % 8)) % 8;
    body[1] = static_cast<std::uint8_t>((body.size() + pad) / 8);
    body[2] = static_cast<std::uint8_t>(pad);
    body.resize(body.size() + pad, 0);
    return body;
}

std::vector<std::uint8_t> encodeTimestampOption(std::uint64_t tsTicks) {
    std::vector<std::uint8_t> opt(16, 0);
    opt[0] = opt_type::TIMESTAMP;
    opt[1] = 2;  // 16 octets
    // opt[2..3] Reserved = 0
    storeBe64(opt.data() + 4, tsTicks);
    // opt[12..15] 对齐填充 = 0
    return opt;
}

std::vector<std::uint8_t> encodeNonceOption(ByteView nonce) {
    if (nonce.empty()) return {};
    std::vector<std::uint8_t> body;
    body.reserve(2 + nonce.size());
    body.push_back(opt_type::NONCE);
    body.push_back(0);
    copyViewInto(body, nonce);
    std::vector<std::uint8_t> opt = align8(body);
    opt[1] = static_cast<std::uint8_t>(opt.size() / 8);
    return opt;
}

std::vector<std::uint8_t> encodeRsaSignatureOption(ByteView keyHash16, ByteView signature) {
    if (keyHash16.size() != 16 || signature.empty()) return {};
    std::vector<std::uint8_t> body;
    body.reserve(4 + 16 + signature.size());
    body.push_back(opt_type::RSA_SIGNATURE);
    body.push_back(0);
    body.push_back(0);  // Reserved
    body.push_back(0);
    copyViewInto(body, keyHash16);
    copyViewInto(body, signature);
    std::vector<std::uint8_t> opt = align8(body);
    opt[1] = static_cast<std::uint8_t>(opt.size() / 8);
    return opt;
}

std::vector<std::uint8_t> encodeRsaSignatureOption(const CryptoCallbacks& crypto,
                                                  ByteView publicKey, ByteView signature) {
    if (!crypto.hash || publicKey.empty() || signature.empty()) return {};
    std::vector<std::uint8_t> digest = crypto.hash(publicKey);
    if (digest.size() < 16) return {};
    ByteView key_hash(digest.data(), 16);
    return encodeRsaSignatureOption(key_hash, signature);
}

// ---------------------------------------------------------------------------
// ICMPv6 校验和 (RFC 2460 伪首部 + RFC 4443)
// ---------------------------------------------------------------------------

std::uint16_t icmpv6Checksum(const Ipv6Address& source, const Ipv6Address& destination,
                             ByteView icmpMessage) {
    std::vector<std::uint8_t> pseudo;
    pseudo.reserve(40 + icmpMessage.size());
    pseudo.insert(pseudo.end(), source.begin(), source.end());
    pseudo.insert(pseudo.end(), destination.begin(), destination.end());
    appendBe32(pseudo, static_cast<std::uint32_t>(icmpMessage.size()));
    pseudo.push_back(0);
    pseudo.push_back(0);
    pseudo.push_back(0);
    pseudo.push_back(0x3A);  // Next Header = ICMPv6
    copyViewInto(pseudo, icmpMessage);

    std::uint32_t sum = 0;
    std::size_t i = 0;
    for (; i + 1 < pseudo.size(); i += 2) {
        sum += static_cast<std::uint32_t>((pseudo[i] << 8) | pseudo[i + 1]);
    }
    if (i < pseudo.size()) sum += static_cast<std::uint32_t>(pseudo[i] << 8);
    while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
    return static_cast<std::uint16_t>(~sum & 0xFFFFu);
}

// ---------------------------------------------------------------------------
// RFC 3972 CGA 核验
// ---------------------------------------------------------------------------

unsigned countLeadingZeroBits(ByteView data) noexcept {
    unsigned zeros = 0;
    for (std::uint8_t byte : data) {
        for (int bit = 7; bit >= 0; --bit) {
            if ((byte >> bit) & 0x1u) return zeros;
            ++zeros;
        }
    }
    return zeros;
}

std::vector<std::uint8_t> buildHash2Input(ByteView modifier16, std::uint8_t collisionCount,
                                           ByteView publicKey, ByteView extensions) {
    std::vector<std::uint8_t> input;
    input.reserve(16 + 8 + 1 + publicKey.size() + extensions.size());
    if (modifier16.size() == 16) copyViewInto(input, modifier16);
    else input.insert(input.end(), 16, 0);
    input.insert(input.end(), 8, 0);  // Subnet Prefix 字段以 8 个零替代
    input.push_back(collisionCount);
    copyViewInto(input, publicKey);
    copyViewInto(input, extensions);
    return input;
}

std::vector<std::uint8_t> buildHash2Input(const CgaOption& cga) {
    return buildHash2Input(cga.modifier, cga.collision_count, cga.public_key, cga.extensions);
}

Result verifyCgaAddress(const Ipv6Address& source, const CgaOption& cga, const CgaPolicy& policy,
                        const HashFunction& hash, CgaVerificationInfo* info) {
    if (!hash) return Result::failure(Error::HashCallbackMissing, "CGA hash callback not set");
    if (cga.modifier.size() != 16 || cga.subnet_prefix.size() != 8) {
        return Result::failure(Error::BadCgaOption, "CGA fixed fields have wrong size");
    }

    if (info) *info = CgaVerificationInfo{};

    // 步骤 1：Collision Count 必须为 0/1/2。
    if (cga.collision_count > policy.max_collision_count || cga.collision_count > 2) {
        return Result::failure(Error::CollisionCountTooHigh,
                               "Collision Count " + std::to_string(cga.collision_count) + " > 2");
    }

    // 步骤 2：CGA Subnet Prefix 必须等于源地址高 64 位。
    for (std::size_t i = 0; i < 8; ++i) {
        if (cga.subnet_prefix[i] != source[i]) {
            return Result::failure(Error::PrefixMismatch,
                                   "CGA Subnet Prefix differs from source address prefix");
        }
    }

    // 步骤 3：Hash1 = H(CGA Parameters) 最左 64 位。
    std::vector<std::uint8_t> hash1 = hash(cga.cga_parameters);
    if (hash1.size() < 8) {
        return Result::failure(Error::HashDigestTooShort, "Hash1 digest shorter than 64 bits");
    }

    const std::uint8_t* iid = source.data() + 8;
    const std::uint8_t sec = static_cast<std::uint8_t>(iid[0] >> 5);  // 最高 3 位

    if (info) {
        info->sec = sec;
        info->collision_count = cga.collision_count;
        info->hash1_integer = loadBe64(hash1.data());
        info->iid_integer = loadBe64(iid);
    }

    // 步骤 4：比对 Hash1 与 IID，忽略 Sec(3 bit) 与 u/g(2 bit)。
    // 首字节仅校验 Sec/u/g 之外的 5 个哈希位 (掩码 0x1C)；其余 7 字节全等。
    constexpr std::uint8_t IID_FIRST_BYTE_COMPARE_MASK =
        static_cast<std::uint8_t>(~(CGA_SEC_MASK_BYTE | CGA_UG_MASK_BYTE));  // 0x1C
    if (((hash1[0] ^ iid[0]) & IID_FIRST_BYTE_COMPARE_MASK) != 0) {
        return Result::failure(Error::Hash1Mismatch,
                               "Hash1 interface identifier mismatch in non-ignored bits");
    }
    for (std::size_t i = 1; i < 8; ++i) {
        if (hash1[i] != iid[i]) {
            return Result::failure(Error::Hash1Mismatch,
                                   "Hash1 interface identifier mismatch at IID byte " +
                                       std::to_string(i));
        }
    }

    // 策略下限：拒绝 Sec 降级 (例如策略要求 Sec>=2 却出示 Sec=0/1)。
    if (sec < policy.min_sec) {
        return Result::failure(Error::SecDowngrade,
                               "CGA Sec " + std::to_string(sec) + " below policy minimum " +
                                   std::to_string(policy.min_sec));
    }

    // 步骤 5：Sec>0 时 Hash2 最左 16*Sec 个前导零必须为零。
    if (policy.verify_hash2 && sec > 0) {
        std::vector<std::uint8_t> h2_input = buildHash2Input(cga);
        std::vector<std::uint8_t> hash2 = hash(ByteView(h2_input));
        if (hash2.size() < 14) {
            return Result::failure(Error::HashDigestTooShort,
                                   "Hash2 digest shorter than 112 bits");
        }
        ByteView hash2_prefix(hash2.data(), 14);  // 最左 112 位
        unsigned zeros = countLeadingZeroBits(hash2_prefix);
        unsigned required = 16u * sec;
        if (info) {
            info->hash2_prefix.assign(hash2.data(), hash2.data() + 14);
            info->leading_zero_bits_hash2 = zeros;
        }
        if (zeros < required) {
            return Result::failure(Error::Hash2ProofInvalid,
                                   "Hash2 has " + std::to_string(zeros) + " leading zero bits, need " +
                                       std::to_string(required) + " for Sec=" + std::to_string(sec));
        }
    }

    return Result::success();
}

// ---------------------------------------------------------------------------
// RFC 3971 规范化签名数据
// ---------------------------------------------------------------------------

std::vector<std::uint8_t> buildSignedOctets(
    ByteView tag, const Ipv6Address& source, const Ipv6Address& destination,
    std::uint8_t icmpType, std::uint8_t icmpCode, std::uint16_t icmpChecksum,
    ByteView ndpHeader, ByteView optionsBeforeSignature) {
    std::vector<std::uint8_t> out;
    out.reserve(tag.size() + 16 + 16 + 4 + ndpHeader.size() + optionsBeforeSignature.size());
    copyViewInto(out, tag);
    out.insert(out.end(), source.begin(), source.end());
    out.insert(out.end(), destination.begin(), destination.end());
    out.push_back(icmpType);
    out.push_back(icmpCode);
    appendBe16(out, icmpChecksum);
    copyViewInto(out, ndpHeader);
    copyViewInto(out, optionsBeforeSignature);
    return out;
}

ByteView optionsBeforeSignature(const ParsedNdMessage& message) {
    for (const OptionRecord& rec : message.options.records) {
        if (rec.type == opt_type::RSA_SIGNATURE) {
            return message.packet.subspan(message.options_start, rec.offset - message.options_start);
        }
    }
    return ByteView();
}

std::vector<std::uint8_t> buildSignedOctets(const ParsedNdMessage& message,
                                             const Ipv6Address& source,
                                             const Ipv6Address& destination) {
    ByteView before = optionsBeforeSignature(message);
    return buildSignedOctets(ByteView(SEND_CGA_MESSAGE_TAG), source, destination,
                             message.icmp_type, message.icmp_code, message.icmp_checksum,
                             message.ndp_header, before);
}

// ---------------------------------------------------------------------------
// 时间戳防重放状态机
// ---------------------------------------------------------------------------

TimestampReplayGuard::TimestampReplayGuard(TimestampPolicy policy) : policy_(policy) {}

TimestampCheckResult TimestampReplayGuard::check(const Ipv6Address& peer,
                                                 std::uint64_t tsNewTicks,
                                                 std::uint64_t rdNewTicks) const {
    TimestampCheckResult result;

    auto it = peers_.find(peer);
    if (it == peers_.end() || !it->second.initialized) {
        // 新邻居：-Delta < (RDnew - TSnew) < +Delta (严格不等号)。
        const std::int64_t diff = static_cast<std::int64_t>(
            static_cast<__int128_t>(rdNewTicks) - static_cast<__int128_t>(tsNewTicks));
        result.rd_minus_ts = diff;
        const __int128_t d = static_cast<__int128_t>(rdNewTicks) -
                             static_cast<__int128_t>(tsNewTicks);
        const __int128_t delta = static_cast<__int128_t>(policy_.delta_ticks);
        result.verdict = (d > -delta && d < delta) ? TimestampVerdict::NewPeerFresh
                                                    : TimestampVerdict::NewPeerOutsideDelta;
        return result;
    }

    const PeerTiming& last = it->second;

    // RFC 3971 §5.3.4.2：RDnew < RDlast 直接丢弃。
    if (rdNewTicks < last.rd_last) {
        result.verdict = TimestampVerdict::ArrivalRollback;
        return result;
    }

    // 严格单调守卫：时间戳不得回退或原样重放。
    if (policy_.strict_monotonic_ts && tsNewTicks <= last.ts_last) {
        result.verdict = TimestampVerdict::TimestampRollback;
        return result;
    }

    // 已知邻居漂移/模糊不等式：
    //   TSnew + Fuzz > TSlast + (RDnew-RDlast)*(1-Drift) - Fuzz
    const std::uint64_t d_rd = rdNewTicks - last.rd_last;
    const std::uint64_t ppm = std::min<std::uint32_t>(policy_.drift_ppm, 1'000'000u);
    const unsigned __int128 expected =
        static_cast<unsigned __int128>(d_rd) * (1'000'000ULL - ppm) / 1'000'000ULL;
    result.expected_ts_advance = static_cast<std::uint64_t>(expected);

    const unsigned __int128 lhs =
        static_cast<unsigned __int128>(tsNewTicks) + policy_.fuzz_ticks;
    unsigned __int128 rhs = static_cast<unsigned __int128>(last.ts_last) + expected;
    if (rhs >= policy_.fuzz_ticks) {
        rhs -= policy_.fuzz_ticks;
    } else {
        rhs = 0;
    }
    result.boundary_lhs = static_cast<std::uint64_t>(lhs);
    result.boundary_rhs = static_cast<std::uint64_t>(rhs);

    result.verdict = (lhs > rhs) ? TimestampVerdict::KnownPeerAccepted
                                 : TimestampVerdict::DriftFuzzFailed;
    return result;
}

void TimestampReplayGuard::commit(const Ipv6Address& peer, std::uint64_t tsNewTicks,
                                 std::uint64_t rdNewTicks) {
    PeerTiming& state = peers_[peer];
    if (!state.initialized) {
        state.initialized = true;
        state.ts_last = tsNewTicks;
        state.rd_last = rdNewTicks;
        return;
    }
    // RFC：仅当 TSnew > TSlast 时更新缓存。
    if (tsNewTicks > state.ts_last) {
        state.ts_last = tsNewTicks;
        state.rd_last = rdNewTicks;
    }
}

const PeerTiming* TimestampReplayGuard::state(const Ipv6Address& peer) const {
    auto it = peers_.find(peer);
    if (it == peers_.end() || !it->second.initialized) return nullptr;
    return &it->second;
}

void TimestampReplayGuard::clear(const Ipv6Address& peer) { peers_.erase(peer); }
void TimestampReplayGuard::reset() { peers_.clear(); }
std::size_t TimestampReplayGuard::peerCount() const { return peers_.size(); }

// ---------------------------------------------------------------------------
// Nonce 跟踪
// ---------------------------------------------------------------------------

void NonceTracker::expect(const Ipv6Address& key, ByteView nonce) {
    pending_[key].assign(nonce.begin(), nonce.end());
}

bool NonceTracker::matches(const Ipv6Address& key, ByteView nonce) const {
    auto it = pending_.find(key);
    if (it == pending_.end()) return false;
    return constantTimeEqual(ByteView(it->second), nonce);
}

bool NonceTracker::consume(const Ipv6Address& key, ByteView nonce) {
    if (!matches(key, nonce)) return false;
    pending_.erase(key);
    return true;
}

void NonceTracker::clear(const Ipv6Address& key) { pending_.erase(key); }
void NonceTracker::reset() { pending_.clear(); }
std::size_t NonceTracker::pendingCount() const { return pending_.size(); }

// ---------------------------------------------------------------------------
// SendValidator
// ---------------------------------------------------------------------------

SendValidator::SendValidator(CryptoCallbacks crypto, SendPolicy policy)
    : crypto_(std::move(crypto)), policy_(std::move(policy)), timing_(policy_.timestamp) {}

Result SendValidator::parsePacket(ByteView packet, ParsedNdMessage& out) const {
    return parseNdMessage(packet, out);
}

Result SendValidator::checkCga(const ParsedNdMessage& message, const Ipv6Address& source,
                               CgaVerificationInfo* info) const {
    if (message.options.cga.empty()) {
        return Result::failure(Error::MissingCgaOption, "no CGA option in message");
    }
    return verifyCgaAddress(source, message.options.cga.front(), policy_.cga, crypto_.hash, info);
}

Result SendValidator::checkKeyHash(const CgaOption& cga, const RsaSignatureOption& sig) const {
    if (!crypto_.hash) return Result::failure(Error::HashCallbackMissing, "hash callback not set");
    std::vector<std::uint8_t> digest = crypto_.hash(cga.public_key);
    if (digest.size() < 16) {
        return Result::failure(Error::HashDigestTooShort, "Key Hash needs 128 bits");
    }
    ByteView expected(digest.data(), 16);
    if (!constantTimeEqual(expected, sig.key_hash)) {
        return Result::failure(Error::KeyHashMismatch,
                               "RSA Signature Key Hash does not match CGA public key");
    }
    return Result::success();
}

Result SendValidator::checkSignature(const ParsedNdMessage& message, const Ipv6Address& source,
                                     const Ipv6Address& destination, bool& valid) const {
    valid = false;
    if (message.options.rsa_signature.empty()) {
        return Result::failure(Error::MissingSignatureOption, "no RSA Signature option");
    }
    if (!crypto_.verify_signature) {
        return Result::failure(Error::SignatureCallbackMissing, "signature verify callback not set");
    }
    if (message.options.cga.empty()) {
        return Result::failure(Error::MissingCgaOption, "CGA option required for verification key");
    }

    const CgaOption& cga = message.options.cga.front();
    const RsaSignatureOption& sig = message.options.rsa_signature.front();
    std::vector<std::uint8_t> signed_octets = buildSignedOctets(message, source, destination);

    ByteView signature = sig.signature_field;
    if (crypto_.signature_length) {
        std::size_t expected_len = 0;
        try {
            expected_len = crypto_.signature_length(cga.public_key);
        } catch (...) {
            return Result::failure(Error::CallbackException, "signature_length callback threw");
        }
        if (expected_len == 0 || expected_len > sig.signature_field.size()) {
            return Result::failure(Error::BadOptionLength,
                                   "signature length inconsistent with RSA option");
        }
        if (policy_.check_signature_padding && sig.signature_field.size() > expected_len) {
            ByteView pad = sig.signature_field.subspan(expected_len);
            for (std::uint8_t b : pad) {
                if (b != 0) {
                    return Result::failure(Error::BadOptionLength,
                                           "RSA Signature option padding must be zero");
                }
            }
        }
        signature = sig.signature_field.subspan(0, expected_len);
    }

    try {
        valid = crypto_.verify_signature(cga.public_key, signature, ByteView(signed_octets));
    } catch (...) {
        return Result::failure(Error::CallbackException, "verify_signature callback threw");
    }
    if (!valid) {
        return Result::failure(Error::SignatureInvalid, "injected signature verification failed");
    }
    return Result::success();
}

Result SendValidator::checkTiming(const ParsedNdMessage& message, const Ipv6Address& source,
                                  std::uint64_t arrivalTicks, TimestampCheckResult* out) const {
    if (message.options.timestamp.empty()) {
        return Result::failure(Error::MissingTimestampOption, "no Timestamp option");
    }
    const TimestampOption& ts = message.options.timestamp.front();
    TimestampCheckResult check = timing_.check(source, ts.ticks, arrivalTicks);
    if (out != nullptr) *out = check;
    switch (check.verdict) {
        case TimestampVerdict::NewPeerFresh:
        case TimestampVerdict::KnownPeerAccepted:
            return Result::success();
        case TimestampVerdict::NewPeerOutsideDelta:
            return Result::failure(Error::TimestampStale,
                                   "new peer timestamp outside Delta window");
        case TimestampVerdict::ArrivalRollback:
            return Result::failure(Error::ArrivalRollback, "RDnew < RDlast arrival clock rollback");
        case TimestampVerdict::TimestampRollback:
            return Result::failure(Error::TimestampReplay,
                                   "TSnew <= TSlast replay/rollback detected");
        case TimestampVerdict::DriftFuzzFailed:
            return Result::failure(Error::TimestampDrift,
                                   "timestamp drift/fuzz inequality failed");
    }
    return Result::failure(Error::InternalError, "unknown timestamp verdict");
}

Result SendValidator::checkNonce(const ParsedNdMessage& message, const Ipv6Address& source,
                                 ByteView expected, const NonceTracker* tracker, bool& ok) const {
    ok = true;
    const NonceOption* nonce = message.options.nonce.empty() ? nullptr
                                                             : &message.options.nonce.front();
    if (nonce != nullptr && nonce->nonce.size() < policy_.min_nonce_bytes) {
        return Result::failure(Error::BadNonceOption, "Nonce shorter than policy minimum");
    }
    if (policy_.require_nonce_option && nonce == nullptr) {
        return Result::failure(Error::MissingNonceOption, "Nonce option required by policy");
    }

    if (!expected.empty()) {
        if (nonce == nullptr) {
            ok = false;
            return Result::failure(Error::NonceMismatch, "expected Nonce but option absent");
        }
        if (!constantTimeEqual(nonce->nonce, expected)) {
            ok = false;
            return Result::failure(Error::NonceMismatch, "Nonce does not match solicitation");
        }
        return Result::success();
    }

    if (tracker != nullptr && nonce != nullptr && !tracker->matches(source, nonce->nonce)) {
        ok = false;
        return Result::failure(Error::NonceMismatch,
                               "Nonce has no pending solicitation for this neighbor");
    }
    return Result::success();
}

namespace {

int sendOptionRank(std::uint8_t type) {
    switch (type) {
        case opt_type::CGA: return 0;
        case opt_type::NONCE: return 1;
        case opt_type::TIMESTAMP: return 2;
        case opt_type::RSA_SIGNATURE: return 3;
        default: return -1;
    }
}

bool validateOptionOrder(const ParsedOptions& options, std::string& detail) {
    int lastRank = -1;
    for (const OptionRecord& rec : options.records) {
        int rank = sendOptionRank(rec.type);
        if (rank < 0) continue;
        if (rank <= lastRank) {
            detail = "SEND options must follow CGA -> Nonce -> Timestamp -> RSA Signature";
            return false;
        }
        lastRank = rank;
    }
    return true;
}

bool containsType(const std::vector<std::uint8_t>& types, std::uint8_t t) {
    return std::find(types.begin(), types.end(), t) != types.end();
}

}  // namespace

Verdict SendValidator::verify(const VerifyInput& input) {
    Verdict verdict;

    verdict.result = parseNdMessage(input.packet, verdict.message);
    if (!verdict.result.ok()) return verdict;

    const ParsedNdMessage& message = verdict.message;

    if (!containsType(policy_.allowed_icmp_types, message.icmp_type)) {
        verdict.result = Result::failure(Error::UnsupportedMessageType,
                                         "ICMPv6 type " + std::to_string(message.icmp_type) +
                                             " not allowed by policy");
        return verdict;
    }

    if (message.options.cga.size() > 1 || message.options.rsa_signature.size() > 1 ||
        message.options.timestamp.size() > 1 || message.options.nonce.size() > 1) {
        verdict.result = Result::failure(Error::DuplicateOption,
                                         "more than one SEND option of the same type");
        return verdict;
    }

    if (policy_.require_cga && message.options.cga.empty()) {
        verdict.result = Result::failure(Error::MissingCgaOption, "CGA option (type 11) absent");
        return verdict;
    }
    if (policy_.require_rsa_signature && message.options.rsa_signature.empty()) {
        verdict.result =
            Result::failure(Error::MissingSignatureOption, "RSA Signature option (type 12) absent");
        return verdict;
    }
    if (policy_.require_timestamp && message.options.timestamp.empty()) {
        verdict.result =
            Result::failure(Error::MissingTimestampOption, "Timestamp option (type 13) absent");
        return verdict;
    }
    if (policy_.require_nonce_option && message.options.nonce.empty()) {
        verdict.result = Result::failure(Error::MissingNonceOption, "Nonce option (type 14) absent");
        return verdict;
    }

    if (policy_.enforce_option_order) {
        std::string order_detail;
        if (!validateOptionOrder(message.options, order_detail)) {
            verdict.result = Result::failure(Error::OptionOrderViolation, order_detail);
            return verdict;
        }
    }

    // 1) CGA / RFC 3972 核验 (含 Sec 策略下限与 Hash2 工作量证明)。
    if (!message.options.cga.empty()) {
        CgaVerificationInfo info;
        Result r = checkCga(message, input.source, &info);
        verdict.sec = info.sec;
        verdict.cga_valid = r.ok();
        if (!r.ok()) {
            verdict.result = r;
            return verdict;
        }
    }

    // 2) Key Hash 与 CGA 公钥绑定 (RFC 3971：两者必须指向同一把密钥)。
    if (policy_.verify_key_hash && !message.options.rsa_signature.empty() &&
        !message.options.cga.empty()) {
        Result r = checkKeyHash(message.options.cga.front(),
                                 message.options.rsa_signature.front());
        verdict.key_hash_valid = r.ok();
        if (!r.ok()) {
            verdict.result = r;
            return verdict;
        }
    }

    // 3) 规范化签名数据与注入验签。
    if (!message.options.rsa_signature.empty()) {
        verdict.signed_octets = buildSignedOctets(message, input.source, input.destination);
        bool signature_valid = false;
        Result r = checkSignature(message, input.source, input.destination, signature_valid);
        verdict.signature_valid = signature_valid;
        if (!r.ok()) {
            verdict.result = r;
            return verdict;
        }
    }

    // 4) Nonce 配对 (显式期望优先；否则使用一次性 NonceTracker)。
    bool nonce_ok = true;
    Result nonce_result = checkNonce(message, input.source, input.expected_nonce,
                                     input.nonces, nonce_ok);
    verdict.nonce_ok = nonce_ok;
    if (!nonce_result.ok()) {
        verdict.result = nonce_result;
        return verdict;
    }
    const NonceOption* nonce = message.options.nonce.empty() ? nullptr
                                                             : &message.options.nonce.front();

    // 5) 时间戳 / 防重放状态机 (纯检查，通过后才提交)。
    if (!message.options.timestamp.empty()) {
        TimestampCheckResult timing_result;
        Result timing_result_r = checkTiming(message, input.source, input.arrival_ticks,
                                             &timing_result);
        verdict.timing = timing_result;
        verdict.timing_accepted = timing_result_r.ok();
        if (!timing_result_r.ok()) {
            verdict.result = timing_result_r;
            return verdict;
        }
    }

    // 6) 全部校验通过：提交时间戳状态并消费一次性 Nonce。
    if (!message.options.timestamp.empty()) {
        timing_.commit(input.source, message.options.timestamp.front().ticks,
                       input.arrival_ticks);
    }
    if (input.nonces != nullptr && nonce != nullptr && input.expected_nonce.empty()) {
        input.nonces->consume(input.source, nonce->nonce);
    }

    verdict.result = Result::success();
    return verdict;
}

}  // namespace send
