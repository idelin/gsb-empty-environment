#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "dnssec/base32hex.hpp"
#include "dnssec/nsec3.hpp"
#include "dnssec/nsec3_hash.hpp"
#include "dnssec/sha1.hpp"
#include "dnssec/verify.hpp"
#include "dnssec/wire_name.hpp"

using namespace dnssec;

namespace {

int g_checks = 0;
int g_failures = 0;
std::string g_current_suite;

void report_failure(const char* expression, const char* file, int line,
                    const std::string& detail) {
    ++g_failures;
    std::cerr << "FAIL [" << g_current_suite << "] " << file << ":" << line
              << ": " << expression;
    if (!detail.empty()) {
        std::cerr << " (" << detail << ")";
    }
    std::cerr << '\n';
}

#define CHECK(cond)                                                      \
    do {                                                                 \
        ++g_checks;                                                      \
        if (!(cond)) {                                                   \
            report_failure(#cond, __FILE__, __LINE__, "");               \
        }                                                                \
    } while (0)

#define CHECK_EQ(actual, expected)                                       \
    do {                                                                 \
        ++g_checks;                                                      \
        auto actual_value = (actual);                                    \
        auto expected_value = (expected);                                \
        if (!(actual_value == expected_value)) {                         \
            report_failure(#actual " == " #expected, __FILE__, __LINE__, \
                           "got " + std::to_string(static_cast<long long>( \
                                         actual_value)));                \
        }                                                                \
    } while (0)

void begin_suite(const std::string& name) {
    g_current_suite = name;
}

std::vector<std::uint8_t> bytes_from_hex(const std::string& hex) {
    std::vector<std::uint8_t> out;
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        auto nibble = [](char ch) -> int {
            if (ch >= '0' && ch <= '9') return ch - '0';
            if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
            if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
            return -1;
        };
        const int high = nibble(hex[i]);
        const int low = nibble(hex[i + 1]);
        out.push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    return out;
}

std::string hex_of(const std::vector<std::uint8_t>& data) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (std::uint8_t byte : data) {
        out.push_back(digits[byte >> 4]);
        out.push_back(digits[byte & 0x0F]);
    }
    return out;
}

std::string hex_of_hash(const Nsec3Hash& hash) {
    return hex_of(std::vector<std::uint8_t>(hash.begin(), hash.end()));
}

Nsec3Hash hash_of(const WireName& name, std::uint16_t iterations,
                  const std::vector<std::uint8_t>& salt) {
    Result<Nsec3Hash> result = nsec3_hash(name, iterations, salt);
    if (!result) {
        throw std::runtime_error("hash_of failed");
    }
    return result.value();
}

WireName make_name(const std::string& dotted) {
    Result<WireName> result = WireName::from_dotted(dotted);
    if (!result) {
        throw std::runtime_error("bad test name: " + dotted);
    }
    return result.value();
}

std::vector<std::uint8_t> build_rdata(
    std::uint8_t flags, std::uint16_t iterations,
    const std::vector<std::uint8_t>& salt, const Nsec3Hash& next_hash,
    const std::vector<std::uint16_t>& types) {
    std::vector<std::uint8_t> rdata;
    rdata.push_back(1);
    rdata.push_back(flags);
    rdata.push_back(static_cast<std::uint8_t>(iterations >> 8));
    rdata.push_back(static_cast<std::uint8_t>(iterations & 0xFF));
    rdata.push_back(static_cast<std::uint8_t>(salt.size()));
    rdata.insert(rdata.end(), salt.begin(), salt.end());
    rdata.push_back(kSha1Length);
    rdata.insert(rdata.end(), next_hash.begin(), next_hash.end());

    std::vector<std::uint16_t> sorted = types;
    std::sort(sorted.begin(), sorted.end());
    std::size_t index = 0;
    while (index < sorted.size()) {
        const std::uint8_t window =
            static_cast<std::uint8_t>(sorted[index] / 256);
        std::uint8_t bitmap[32] = {};
        while (index < sorted.size() &&
               static_cast<std::uint8_t>(sorted[index] / 256) == window) {
            const std::uint16_t rtype = sorted[index];
            const std::size_t offset = rtype % 256;
            bitmap[offset / 8] = static_cast<std::uint8_t>(
                bitmap[offset / 8] | static_cast<std::uint8_t>(0x80U >> (offset % 8)));
            ++index;
        }
        std::size_t length = 32;
        while (length > 0 && bitmap[length - 1] == 0U) {
            --length;
        }
        rdata.push_back(window);
        rdata.push_back(static_cast<std::uint8_t>(length));
        rdata.insert(rdata.end(), bitmap, bitmap + length);
    }
    return rdata;
}

Nsec3Record make_record(const Nsec3Hash& owner, const Nsec3Hash& next,
                        std::uint8_t flags, std::uint16_t iterations,
                        const std::vector<std::uint8_t>& salt,
                        const std::vector<std::uint16_t>& types) {
    Nsec3Record record;
    record.owner = owner;
    auto parsed =
        Nsec3Rdata::parse(build_rdata(flags, iterations, salt, next, types));
    if (!parsed) {
        throw std::runtime_error("make_record: invalid RDATA");
    }
    record.rdata = std::move(parsed).value();
    return record;
}

Nsec3Record make_covering_record(
    const Nsec3Hash& target, bool opt_out, std::uint16_t iterations,
    const std::vector<std::uint8_t>& salt,
    const std::vector<std::uint16_t>& types) {
    // Build a guaranteed interior interval around target by nudging a byte
    // that never wraps (stays within (0, 255)).
    Nsec3Hash owner = target;
    Nsec3Hash next = target;
    for (std::size_t i = 0; i < owner.size(); ++i) {
        if (owner[i] > 0x10U && owner[i] < 0xEFU) {
            owner[i] = static_cast<std::uint8_t>(owner[i] - 1U);
            next[i] = static_cast<std::uint8_t>(next[i] + 1U);
            break;
        }
    }
    return make_record(owner, next, opt_out ? 1U : 0U, iterations, salt,
                       types);
}

}  // namespace

int main() {
    // ------------------------------------------------------------------
    begin_suite("sha1");
    {
        struct Vector {
            std::string input;
            std::string expected;
        };
        const Vector vectors[] = {
            {"", "da39a3ee5e6b4b0d3255bfef95601890afd80709"},
            {"abc", "a9993e364706816aba3e25717850c26c9cd0d89d"},
            {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
             "84983e441c3bd26ebaae4aa1f95129e5e54670f1"},
        };
        for (const auto& vector : vectors) {
            const auto* data =
                reinterpret_cast<const std::uint8_t*>(vector.input.data());
            Sha1Digest digest = Sha1::hash(data, vector.input.size());
            CHECK(hex_of_hash(digest) == vector.expected);
        }

        // Streaming updates across block boundaries must equal one-shot hash.
        Sha1 streaming;
        const std::string chunk = "abcdefghijklmnopqrstuvwxyz";
        for (int i = 0; i < 10; ++i) {
            streaming.update(
                reinterpret_cast<const std::uint8_t*>(chunk.data()),
                chunk.size());
        }
        std::string joined;
        for (int i = 0; i < 10; ++i) joined += chunk;
        const auto* joined_ptr =
            reinterpret_cast<const std::uint8_t*>(joined.data());
        CHECK(hex_of_hash(streaming.finish()) ==
              hex_of_hash(Sha1::hash(joined_ptr, joined.size())));
    }

    // ------------------------------------------------------------------
    begin_suite("base32hex");
    {
        struct Vector {
            std::string raw;
            std::string encoded;
        };
        const Vector vectors[] = {
            {"", ""},
            {"f", "co"},
            {"fo", "cpng"},
            {"foo", "cpnmu"},
            {"foob", "cpnmuog"},
            {"fooba", "cpnmuoj1"},
            {"foobar", "cpnmuoj1e8"},
        };
        for (const auto& vector : vectors) {
            const auto* data =
                reinterpret_cast<const std::uint8_t*>(vector.raw.data());
            auto encoded = base32_hex_encode(data, vector.raw.size());
            CHECK(encoded.ok());
            CHECK(encoded.value() == vector.encoded);
            auto decoded = base32_hex_decode(vector.encoded);
            CHECK(decoded.ok());
            CHECK(std::string(decoded.value().begin(),
                              decoded.value().end()) == vector.raw);
        }

        auto padded = base32_hex_decode("CPNMUOJ1E8======");
        CHECK(padded.ok());
        CHECK(std::string(padded.value().begin(), padded.value().end()) ==
              "foobar");

        auto bad = base32_hex_decode("cpnmuoj1e8z");
        CHECK(!bad.ok());
        CHECK_EQ(static_cast<int>(bad.error()),
                 static_cast<int>(ErrorCode::kInvalidBase32Hex));
    }

    // ------------------------------------------------------------------
    begin_suite("nsec3_hash_rfc5155_b1");
    {
        WireName qname = make_name("example.");
        const std::vector<std::uint8_t> salt = bytes_from_hex("aabbccdd");

        // Independent, hand-unrolled RFC 5155 section 5 computation:
        //   x0 = H(wire(qname));  xi = H(x(i-1) + salt);  output = base32(xk)
        // This re-derives the result without calling nsec3_hash(), so it
        // genuinely cross-checks the library's iterative loop.
        const std::vector<std::uint8_t> wire = qname.to_wire();
        Sha1Digest manual = Sha1::hash(wire);
        for (int round = 0; round < 12; ++round) {
            std::vector<std::uint8_t> material(manual.begin(), manual.end());
            material.insert(material.end(), salt.begin(), salt.end());
            manual = Sha1::hash(material);
        }
        auto manual_encoded = base32_hex_encode(
            std::vector<std::uint8_t>(manual.begin(), manual.end()));

        auto encoded = nsec3_hash_encoded(qname, 12, salt);
        CHECK(encoded.ok());
        CHECK(encoded.value() == manual_encoded.value());
        // Captured deterministic value for this exact parameter set.
        CHECK(encoded.value() == "1ppis9v2dq2bg59b4ggs2eickn3dc84r");

        // Iteration 0 reduces to SHA-1(wire name) then Base32Hex.
        auto zero = nsec3_hash_encoded(qname, 0, {});
        CHECK(zero.ok());
        const Sha1Digest direct = Sha1::hash(wire);
        auto direct_encoded = base32_hex_encode(
            std::vector<std::uint8_t>(direct.begin(), direct.end()));
        CHECK(zero.value() == direct_encoded.value());
        // A second fixed vector: H(wire "example.") with no salt/iterations.
        CHECK(zero.value() == "3msev9usmd4br9s97v51r2tdvmr9iqo1");

        auto too_high = nsec3_hash(qname, 101, salt);
        CHECK(!too_high.ok());
        CHECK_EQ(static_cast<int>(too_high.error()),
                 static_cast<int>(ErrorCode::kIterationsTooHigh));
        auto at_limit = nsec3_hash(qname, 100, salt);
        CHECK(at_limit.ok());
    }

    // ------------------------------------------------------------------
    begin_suite("wire_name");
    {
        auto root = WireName::parse(std::vector<std::uint8_t>{0});
        CHECK(root.ok());
        CHECK(root.value().is_root());
        CHECK(root.value().to_dotted() == ".");

        std::vector<std::uint8_t> wire = {
            3, 'w', 'w', 'w',
            7, 'E', 'x', 'a', 'm', 'p', 'l', 'e',
            3, 'C', 'O', 'M', 0};
        auto name = WireName::parse(wire);
        CHECK(name.ok());
        CHECK_EQ(static_cast<int>(name.value().label_count()), 3);
        CHECK(name.value().to_dotted() == "www.example.com.");
        CHECK(name.value().to_wire() ==
              std::vector<std::uint8_t>(
                  {3, 'w', 'w', 'w', 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e',
                   3, 'c', 'o', 'm', 0}));

        WireName dotted_name = make_name("WWW.Example.COM");
        CHECK(dotted_name.equals(name.value()));
        CHECK(dotted_name.parent().to_dotted() == "example.com.");
        CHECK(name.value().wildcard_child().to_dotted() ==
              "*.www.example.com.");

        std::vector<std::uint8_t> pointer = {3, 'w', 'w', 'w', 0xC0, 0x00};
        auto ptr = WireName::parse(pointer);
        CHECK(!ptr.ok());
        CHECK_EQ(static_cast<int>(ptr.error()),
                 static_cast<int>(ErrorCode::kCompressionPointerRejected));

        std::vector<std::uint8_t> extended = {0x41, 'a', 0};
        auto ext = WireName::parse(extended);
        CHECK(!ext.ok());
        CHECK_EQ(static_cast<int>(ext.error()),
                 static_cast<int>(ErrorCode::kExtendedLabelRejected));

        std::vector<std::uint8_t> truncated = {5, 'a', 'b', 0};
        auto trunc = WireName::parse(truncated);
        CHECK(!trunc.ok());
        CHECK_EQ(static_cast<int>(trunc.error()),
                 static_cast<int>(ErrorCode::kTruncatedInput));

        // Four full 63-byte labels exceed the 255-byte total name limit.
        std::vector<std::uint8_t> long_label;
        for (int i = 0; i < 4; ++i) {
            long_label.push_back(63);
            long_label.insert(long_label.end(), 63,
                              static_cast<std::uint8_t>('a' + i));
        }
        long_label.push_back(0);
        auto long_lbl = WireName::parse(long_label);
        CHECK(!long_lbl.ok());
        CHECK_EQ(static_cast<int>(long_lbl.error()),
                 static_cast<int>(ErrorCode::kNameTooLong));

        // A length octet of 64 (0b01000000) is the obsolete extended-label
        // type (leading bits 01), not a 64-byte label, and must be rejected.
        std::vector<std::uint8_t> one_long;
        one_long.push_back(64);
        one_long.insert(one_long.end(), 64, 'a');
        one_long.push_back(0);
        auto one_long_name = WireName::parse(one_long);
        CHECK(!one_long_name.ok());
        CHECK_EQ(static_cast<int>(one_long_name.error()),
                 static_cast<int>(ErrorCode::kExtendedLabelRejected));

        // Total wire length above 255 bytes (many 8-byte labels).
        std::vector<std::uint8_t> oversized;
        for (int i = 0; i < 32; ++i) {
            oversized.push_back(8);
            oversized.insert(oversized.end(), 8, 'a');
        }
        oversized.push_back(0);
        auto over = WireName::parse(oversized);
        CHECK(!over.ok());
        CHECK_EQ(static_cast<int>(over.error()),
                 static_cast<int>(ErrorCode::kNameTooLong));

        auto empty = WireName::parse(nullptr, 0);
        CHECK(!empty.ok());
    }

    // ------------------------------------------------------------------
    begin_suite("nsec3_rdata");
    {
        const std::vector<std::uint8_t> salt = bytes_from_hex("aabbccdd");
        Nsec3Hash next{};
        next.fill(0xAB);
        std::vector<std::uint8_t> rdata =
            build_rdata(0x01, 12, salt, next, {1, 2, 46, 47, 257});
        auto parsed = Nsec3Rdata::parse(rdata);
        CHECK(parsed.ok());
        CHECK(parsed.value().opt_out());
        CHECK_EQ(static_cast<int>(parsed.value().iterations()), 12);
        CHECK(parsed.value().salt() == salt);
        CHECK(parsed.value().next_hashed_owner() == next);
        CHECK(parsed.value().has_type(1));
        CHECK(parsed.value().has_type(46));
        CHECK(parsed.value().has_type(257));
        CHECK(!parsed.value().has_type(16));

        // Non-opt-out flag has the bit clear.
        auto no_opt = Nsec3Rdata::parse(
            build_rdata(0, 1, salt, next, {1}));
        CHECK(no_opt.ok());
        CHECK(!no_opt.value().opt_out());

        // Unsupported hash algorithm.
        std::vector<std::uint8_t> bad_alg = rdata;
        bad_alg[0] = 2;
        auto alg = Nsec3Rdata::parse(bad_alg);
        CHECK(!alg.ok());
        CHECK_EQ(static_cast<int>(alg.error()),
                 static_cast<int>(ErrorCode::kHashAlgorithmUnsupported));

        // Reserved flag bits set.
        std::vector<std::uint8_t> bad_flags = rdata;
        bad_flags[1] = 0x80;
        auto flags = Nsec3Rdata::parse(bad_flags);
        CHECK(!flags.ok());
        CHECK_EQ(static_cast<int>(flags.error()),
                 static_cast<int>(ErrorCode::kReservedFlagsSet));

        // Iteration DoS ceiling (RFC 9276).
        auto dos = Nsec3Rdata::parse(
            build_rdata(0, 101, salt, next, {1}));
        CHECK(!dos.ok());
        CHECK_EQ(static_cast<int>(dos.error()),
                 static_cast<int>(ErrorCode::kIterationsTooHigh));

        // Common valid RDATA prefix ending right after the 20-byte hash.
        const std::size_t hash_len_offset = 5 + salt.size();
        const std::size_t bitmap_start = hash_len_offset + 1 + 20;

        // Wrong hash length: keep the full 20-byte hash in the buffer so the
        // parser rejects on the length field, not on truncation.
        std::vector<std::uint8_t> bad_hash_len;
        bad_hash_len.assign(
            rdata.begin(),
            rdata.begin() + static_cast<std::ptrdiff_t>(hash_len_offset));
        bad_hash_len.push_back(19);
        bad_hash_len.insert(bad_hash_len.end(), next.begin(), next.end());
        auto hash_len = Nsec3Rdata::parse(bad_hash_len);
        CHECK(!hash_len.ok());
        CHECK_EQ(static_cast<int>(hash_len.error()),
                 static_cast<int>(ErrorCode::kHashLengthInvalid));

        // Out-of-order / duplicate bitmap windows.  Build fresh tails on top
        // of a valid fixed prefix (no windows appended yet).
        std::vector<std::uint8_t> prefix;
        prefix.assign(
            rdata.begin(),
            rdata.begin() + static_cast<std::ptrdiff_t>(bitmap_start));

        std::vector<std::uint8_t> manual = prefix;
        manual.push_back(0);                 // window 0
        manual.push_back(1);                 // length 1
        manual.push_back(0x40);              // bit -> type 1
        manual.push_back(0);                 // duplicate window 0
        manual.push_back(1);
        manual.push_back(0x01);              // type 7
        auto duplicate = Nsec3Rdata::parse(manual);
        CHECK(!duplicate.ok());
        CHECK_EQ(static_cast<int>(duplicate.error()),
                 static_cast<int>(ErrorCode::kBitmapWindowDuplicate));

        std::vector<std::uint8_t> reversed = prefix;
        reversed.push_back(2);               // window 2 first
        reversed.push_back(1);
        reversed.push_back(0x80);
        reversed.push_back(1);               // window 1 later -> out of order
        reversed.push_back(1);
        reversed.push_back(0x80);
        auto order = Nsec3Rdata::parse(reversed);
        CHECK(!order.ok());
        CHECK_EQ(static_cast<int>(order.error()),
                 static_cast<int>(ErrorCode::kBitmapWindowOutOfOrder));

        // Bitmap length out of range and trailing-zero octet.
        std::vector<std::uint8_t> bad_bm_len = prefix;
        bad_bm_len.push_back(0);
        bad_bm_len.push_back(33);
        bad_bm_len.insert(bad_bm_len.end(), 33, 0x80);
        auto bm_len = Nsec3Rdata::parse(bad_bm_len);
        CHECK(!bm_len.ok());
        CHECK_EQ(static_cast<int>(bm_len.error()),
                 static_cast<int>(ErrorCode::kBitmapLengthInvalid));

        std::vector<std::uint8_t> trailing = prefix;
        trailing.push_back(0);
        trailing.push_back(2);
        trailing.push_back(0x80);
        trailing.push_back(0x00);            // trailing zero octet
        auto trail = Nsec3Rdata::parse(trailing);
        CHECK(!trail.ok());
        CHECK_EQ(static_cast<int>(trail.error()),
                 static_cast<int>(ErrorCode::kBitmapTrailingZero));

        auto truncated = Nsec3Rdata::parse(std::vector<std::uint8_t>{1, 0});
        CHECK(!truncated.ok());
        CHECK_EQ(static_cast<int>(truncated.error()),
                 static_cast<int>(ErrorCode::kTruncatedInput));
    }

    // ------------------------------------------------------------------
    begin_suite("ring_coverage");
    {
        Nsec3Hash owner{};
        Nsec3Hash next{};
        Nsec3Hash target{};

        // Ascending interval (owner < next): strict interior only.
        owner.fill(0x00);
        owner.front() = 0x10;
        next.fill(0x00);
        next.front() = 0x20;
        target.fill(0x00);
        target.front() = 0x15;
        CHECK(nsec3_covers(owner, next, target));
        target.front() = 0x10;  // equals owner -> not covered
        CHECK(!nsec3_covers(owner, next, target));
        target.front() = 0x20;  // equals next -> not covered
        CHECK(!nsec3_covers(owner, next, target));
        target.front() = 0x05;  // below owner
        CHECK(!nsec3_covers(owner, next, target));
        target.front() = 0x30;  // above next
        CHECK(!nsec3_covers(owner, next, target));

        // Wrap-around interval (owner > next): outside [next, owner].
        owner.front() = 0xF0;
        next.front() = 0x20;
        target.front() = 0x10;  // below next -> in wrap region
        CHECK(nsec3_covers(owner, next, target));
        target.front() = 0x95;  // between next and owner -> not covered
        CHECK(!nsec3_covers(owner, next, target));
        target.front() = 0x20;  // equals next
        CHECK(!nsec3_covers(owner, next, target));
        target.front() = 0xF0;  // equals owner
        CHECK(!nsec3_covers(owner, next, target));

        // Single-point interval (owner == next): whole ring minus owner.
        owner.front() = 0x55;
        next.front() = 0x55;
        target.front() = 0x55;
        CHECK(!nsec3_covers(owner, next, target));
        target.front() = 0x54;
        CHECK(nsec3_covers(owner, next, target));

        // High-byte ordering: differing in a trailing byte still compares.
        Nsec3Hash a{};
        Nsec3Hash b{};
        Nsec3Hash t{};
        a.fill(0x00);
        b.fill(0x00);
        t.fill(0x00);
        a.back() = 0x01;
        b.back() = 0x05;
        t.back() = 0x03;
        CHECK(nsec3_covers(a, b, t));
    }

    // ------------------------------------------------------------------
    begin_suite("nxdomain_proof");
    {
        const std::uint16_t iterations = 5;
        const std::vector<std::uint8_t> salt = bytes_from_hex("0102");

        auto zone = make_name("example.");
        auto host = make_name("host1.example.");
        const Nsec3Hash h_zone = hash_of(zone, iterations, salt);
        const Nsec3Hash h_host = hash_of(host, iterations, salt);
        const Nsec3Hash h_nc =
            hash_of(make_name("missing.example."), iterations, salt);
        const Nsec3Hash h_wild =
            hash_of(zone.wildcard_child(), iterations, salt);

        std::vector<Nsec3Record> records;
        // Closest encloser owner record.
        records.push_back(make_record(h_zone, h_host, 0, iterations, salt,
                                      {2, 46, 47}));
        // Covers both the next-closer name and "*.<encloser>".
        records.push_back(make_covering_record(h_nc, false, iterations, salt,
                                               {1, 46, 47}));
        records.push_back(make_covering_record(h_wild, false, iterations, salt,
                                               {1, 46, 47}));

        auto good = verify_nxdomain(records,
                                    make_name("a.missing.example."));
        CHECK(good.secure());
        CHECK_EQ(static_cast<int>(good.kind),
                 static_cast<int>(ProofKind::kNxdomain));

        // Forge attempt: remove the wildcard-covering record.
        std::vector<Nsec3Record> no_wildcard(records.begin(),
                                             records.end() - 1);
        auto forged = verify_nxdomain(
            no_wildcard, make_name("a.missing.example."));
        CHECK(!forged.secure());
        CHECK_EQ(static_cast<int>(forged.error),
                 static_cast<int>(ErrorCode::kWildcardNotCovered));

        // Forge attempt: remove the closest encloser owner record.
        std::vector<Nsec3Record> no_ce(records.begin() + 1, records.end());
        auto fake_ce = verify_nxdomain(
            no_ce, make_name("a.missing.example."));
        CHECK(!fake_ce.secure());
        CHECK_EQ(static_cast<int>(fake_ce.error),
                 static_cast<int>(ErrorCode::kClosestEncloserMissing));

        // Opt-Out covering record turns the proof into an insecure delegation.
        std::vector<Nsec3Record> insecure = records;
        insecure[1] = make_covering_record(h_nc, true, iterations, salt,
                                           {1, 46, 47});
        auto opt_out = verify_nxdomain(
            insecure, make_name("a.missing.example."));
        CHECK(opt_out.insecure());
        CHECK_EQ(static_cast<int>(opt_out.kind),
                 static_cast<int>(ProofKind::kUnsignedDelegation));

        // Mismatched NSEC3 parameters cannot validate.
        std::vector<Nsec3Record> mismatched = records;
        mismatched[0] = make_record(h_zone, h_host, 0, 6, salt, {2, 46, 47});
        auto mismatch = verify_nxdomain(
            mismatched, make_name("a.missing.example."));
        CHECK(!mismatch.secure());
        CHECK_EQ(static_cast<int>(mismatch.error),
                 static_cast<int>(ErrorCode::kParameterMismatch));

        auto empty = verify_nxdomain({}, make_name("x.example."));
        CHECK(!empty.secure());
        CHECK_EQ(static_cast<int>(empty.error),
                 static_cast<int>(ErrorCode::kNoNsec3Records));
    }

    // ------------------------------------------------------------------
    begin_suite("nodata_proof");
    {
        const std::uint16_t iterations = 3;
        const std::vector<std::uint8_t> salt;  // empty salt

        auto host = make_name("mail.example.");
        const Nsec3Hash h_host = hash_of(host, iterations, salt);
        Nsec3Hash next = h_host;
        ++next.front();

        // Exact match owner that lists A/RRSIG/NSEC3 but not MX and no CNAME.
        std::vector<Nsec3Record> records;
        records.push_back(make_record(h_host, next, 0, iterations, salt,
                                      {1, 46, 47}));

        auto nodata = verify_nodata(records, host, 15);  // MX
        CHECK(nodata.secure());
        CHECK_EQ(static_cast<int>(nodata.kind),
                 static_cast<int>(ProofKind::kNodata));

        // QTYPE present -> cannot prove NODATA.
        auto has_type = verify_nodata(records, host, 1);  // A
        CHECK(!has_type.secure());
        CHECK_EQ(static_cast<int>(has_type.error),
                 static_cast<int>(ErrorCode::kQtypePresent));

        // A CNAME-bearing owner cannot be used for NODATA of another type.
        std::vector<Nsec3Record> cname_records;
        cname_records.push_back(make_record(h_host, next, 0, iterations, salt,
                                            {5, 46, 47}));
        auto with_cname = verify_nodata(cname_records, host, 15);
        CHECK(!with_cname.secure());
        CHECK_EQ(static_cast<int>(with_cname.error),
                 static_cast<int>(ErrorCode::kCnamePresent));

        // Empty non-terminal: only NSEC3 + RRSIG in the bitmap.
        std::vector<Nsec3Record> ent_records;
        ent_records.push_back(make_record(h_host, next, 0, iterations, salt,
                                          {46, 47}));
        auto ent = verify_nodata(ent_records, host, 1);
        CHECK(ent.secure());
        CHECK_EQ(static_cast<int>(ent.kind),
                 static_cast<int>(ProofKind::kNodataEmptyNonTerminal));

        // Wildcard NODATA: covered qname, encloser owner, wildcard owner that
        // lacks the qtype.
        auto zone = make_name("example.");
        const Nsec3Hash h_zone = hash_of(zone, iterations, salt);
        const Nsec3Hash h_wild =
            hash_of(zone.wildcard_child(), iterations, salt);
        const Nsec3Hash h_q =
            hash_of(make_name("deep.sub.example."), iterations, salt);
        std::vector<Nsec3Record> wildcard_records;
        wildcard_records.push_back(make_record(h_zone, h_host, 0, iterations,
                                               salt, {2, 46, 47}));
        wildcard_records.push_back(make_record(h_wild, h_host, 0, iterations,
                                               salt, {1, 46, 47}));
        wildcard_records.push_back(make_covering_record(
            h_q, false, iterations, salt, {1, 46, 47}));

        auto wildcard_nodata = verify_nodata(
            wildcard_records, make_name("deep.sub.example."), 15);
        CHECK(wildcard_nodata.secure());
        CHECK_EQ(static_cast<int>(wildcard_nodata.kind),
                 static_cast<int>(ProofKind::kNodataWildcard));

        // Wildcard exists but carries the qtype -> bogus.
        std::vector<Nsec3Record> wildcard_mx = wildcard_records;
        wildcard_mx[1] = make_record(h_wild, h_host, 0, iterations, salt,
                                     {15, 46, 47});
        auto wild_has_mx = verify_nodata(
            wildcard_mx, make_name("deep.sub.example."), 15);
        CHECK(!wild_has_mx.secure());
        CHECK_EQ(static_cast<int>(wild_has_mx.error),
                 static_cast<int>(ErrorCode::kQtypePresent));

        // A direct child of the encloser covered by an Opt-Out NSEC3 is an
        // insecure delegation, never a secure NODATA.  The encloser record's
        // "next" is kept outside the target's covering interval.
        const Nsec3Hash h_child =
            hash_of(make_name("child.example."), iterations, salt);
        Nsec3Hash encloser_next = h_zone;
        encloser_next.back() =
            static_cast<std::uint8_t>(encloser_next.back() + 7U);
        std::vector<Nsec3Record> opt_out;
        opt_out.push_back(make_record(h_zone, encloser_next, 0, iterations,
                                      salt, {2, 46, 47}));
        opt_out.push_back(make_covering_record(
            h_child, true, iterations, salt, {1, 46, 47}));
        auto insecure = verify_nodata(
            opt_out, make_name("child.example."), 15);
        CHECK(insecure.insecure());
        CHECK_EQ(static_cast<int>(insecure.kind),
                 static_cast<int>(ProofKind::kUnsignedDelegation));
    }

    // ------------------------------------------------------------------
    begin_suite("unsigned_delegation");
    {
        const std::uint16_t iterations = 2;
        const std::vector<std::uint8_t> salt = bytes_from_hex("ff");
        auto target_name = make_name("node.example.");
        const Nsec3Hash h_target = hash_of(target_name, iterations, salt);

        std::vector<Nsec3Record> opt_out;
        opt_out.push_back(make_covering_record(h_target, true, iterations,
                                               salt, {1, 46, 47}));
        auto insecure = verify_unsigned_delegation(opt_out, target_name);
        CHECK(insecure.insecure());
        CHECK_EQ(static_cast<int>(insecure.kind),
                 static_cast<int>(ProofKind::kUnsignedDelegation));

        // A normal (non-opt-out) covering record is not an unsigned delegation.
        std::vector<Nsec3Record> signed_cover;
        signed_cover.push_back(make_covering_record(h_target, false,
                                                    iterations, salt,
                                                    {1, 46, 47}));
        auto secure = verify_unsigned_delegation(signed_cover, target_name);
        CHECK(!secure.insecure());
        CHECK_EQ(static_cast<int>(secure.error),
                 static_cast<int>(ErrorCode::kNoProof));

        // Nothing covers the name.
        auto none = verify_unsigned_delegation(
            std::vector<Nsec3Record>{}, target_name);
        CHECK(!none.insecure());
        CHECK_EQ(static_cast<int>(none.error),
                 static_cast<int>(ErrorCode::kNoNsec3Records));
    }

    // ------------------------------------------------------------------
    begin_suite("wildcard_expansion");
    {
        const std::uint16_t iterations = 4;
        const std::vector<std::uint8_t> salt = bytes_from_hex("ab");

        auto zone = make_name("example.");
        const Nsec3Hash h_zone = hash_of(zone, iterations, salt);
        const Nsec3Hash h_wild =
            hash_of(zone.wildcard_child(), iterations, salt);
        const Nsec3Hash h_nc =
            hash_of(make_name("anything.example."), iterations,
                    salt);

        std::vector<Nsec3Record> records;
        records.push_back(make_record(h_zone, h_wild, 0, iterations, salt,
                                      {2, 46, 47}));
        records.push_back(make_covering_record(h_nc, false, iterations, salt,
                                               {1, 46, 47}));
        // The source wildcard must exist as an NSEC3 owner.
        Nsec3Hash wild_next = h_wild;
        ++wild_next.front();
        records.push_back(make_record(h_wild, wild_next, 0, iterations, salt,
                                      {1, 46, 47}));

        auto expansion = verify_wildcard_expansion(
            records, make_name("host.anything.example."));
        CHECK(expansion.secure());
        CHECK_EQ(static_cast<int>(expansion.kind),
                 static_cast<int>(ProofKind::kWildcardExpansion));

        // Missing wildcard owner: expansion cannot be proven.
        std::vector<Nsec3Record> no_wild(records.begin(), records.end() - 1);
        auto missing_wild = verify_wildcard_expansion(
            no_wild, make_name("host.anything.example."));
        CHECK(!missing_wild.secure());
        CHECK_EQ(static_cast<int>(missing_wild.error),
                 static_cast<int>(ErrorCode::kWildcardDoesNotExist));

        // Missing next-closer coverage: forged expansion.
        std::vector<Nsec3Record> no_nc;
        no_nc.push_back(records[0]);
        no_nc.push_back(records[2]);
        auto missing_nc = verify_wildcard_expansion(
            no_nc, make_name("host.anything.example."));
        CHECK(!missing_nc.secure());
        CHECK_EQ(static_cast<int>(missing_nc.error),
                 static_cast<int>(ErrorCode::kNextCloserNotCovered));

        // Opt-Out covering record: insecure rather than a valid expansion.
        std::vector<Nsec3Record> opt_out = records;
        opt_out[1] = make_covering_record(h_nc, true, iterations, salt,
                                          {1, 46, 47});
        auto insecure = verify_wildcard_expansion(
            opt_out, make_name("host.anything.example."));
        CHECK(insecure.insecure());
    }

    if (g_failures != 0) {
        std::cerr << "\n" << g_failures << " of " << g_checks
                  << " checks failed\n";
        return 1;
    }
    std::cout << "All " << g_checks << " checks passed\n";
    return 0;
}
