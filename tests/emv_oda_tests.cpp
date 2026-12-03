#include "emv/emv_oda.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using emv::Bytes;

int failures = 0;

void check(bool condition, const std::string& name) {
    if (condition) {
        std::cout << "[PASS] " << name << '\n';
    } else {
        std::cout << "[FAIL] " << name << '\n';
        ++failures;
    }
}

void check_code(const emv::Status& status, emv::ErrorCode expected,
                const std::string& name) {
    const bool ok = status.code == expected;
    if (!ok) {
        std::cout << "       got " << static_cast<int>(status.code) << ": "
                  << status.message << '\n';
    }
    check(ok, name);
}

Bytes bytes(std::initializer_list<int> values) {
    Bytes result;
    result.reserve(values.size());
    for (int value : values) {
        result.push_back(static_cast<std::uint8_t>(value));
    }
    return result;
}

Bytes repeated(std::size_t count, std::uint8_t value) {
    return Bytes(count, value);
}

std::uint32_t rol(std::uint32_t value, unsigned count) {
    return (value << count) | (value >> (32 - count));
}

Bytes sha1(const Bytes& input) {
    std::uint32_t h0 = 0x67452301u;
    std::uint32_t h1 = 0xEFCDAB89u;
    std::uint32_t h2 = 0x98BADCFEu;
    std::uint32_t h3 = 0x10325476u;
    std::uint32_t h4 = 0xC3D2E1F0u;

    Bytes padded = input;
    padded.push_back(0x80);
    while (padded.size() % 64 != 56) {
        padded.push_back(0x00);
    }
    const std::uint64_t bit_length =
        static_cast<std::uint64_t>(input.size()) * 8u;
    for (int shift = 56; shift >= 0; shift -= 8) {
        padded.push_back(static_cast<std::uint8_t>(
            (bit_length >> static_cast<unsigned>(shift)) & 0xFF));
    }

    for (std::size_t offset = 0; offset < padded.size(); offset += 64) {
        std::array<std::uint32_t, 80> words{};
        for (std::size_t i = 0; i < 16; ++i) {
            words[i] = (static_cast<std::uint32_t>(padded[offset + 4 * i])
                        << 24) |
                       (static_cast<std::uint32_t>(padded[offset + 4 * i + 1])
                        << 16) |
                       (static_cast<std::uint32_t>(padded[offset + 4 * i + 2])
                        << 8) |
                       static_cast<std::uint32_t>(
                           padded[offset + 4 * i + 3]);
        }
        for (std::size_t i = 16; i < 80; ++i) {
            words[i] = rol(words[i - 3] ^ words[i - 8] ^ words[i - 14] ^
                               words[i - 16],
                               1);
        }

        std::uint32_t a = h0;
        std::uint32_t b = h1;
        std::uint32_t c = h2;
        std::uint32_t d = h3;
        std::uint32_t e = h4;

        for (std::size_t i = 0; i < 80; ++i) {
            std::uint32_t f = 0;
            std::uint32_t k = 0;
            if (i < 20) {
                f = (b & c) | ((~b) & d);
                k = 0x5A827999u;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1u;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCu;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6u;
            }
            const std::uint32_t temp =
                rol(a, 5) + f + e + k + words[i];
            e = d;
            d = c;
            c = rol(b, 30);
            b = a;
            a = temp;
        }

        h0 += a;
        h1 += b;
        h2 += c;
        h3 += d;
        h4 += e;
    }

    Bytes digest;
    digest.reserve(20);
    for (std::uint32_t word : {h0, h1, h2, h3, h4}) {
        digest.push_back(static_cast<std::uint8_t>((word >> 24) & 0xFF));
        digest.push_back(static_cast<std::uint8_t>((word >> 16) & 0xFF));
        digest.push_back(static_cast<std::uint8_t>((word >> 8) & 0xFF));
        digest.push_back(static_cast<std::uint8_t>(word & 0xFF));
    }
    return digest;
}

emv::HashFunction test_hash() {
    return [](emv::HashAlgorithm algorithm, const Bytes& input) {
        if (algorithm == emv::HashAlgorithm::Sha1) {
            return sha1(input);
        }
        return Bytes{};
    };
}

Bytes deterministic_key(std::size_t size, std::uint8_t seed) {
    Bytes key(size);
    for (std::size_t i = 0; i < size; ++i) {
        key[i] = static_cast<std::uint8_t>(seed + (i * 37u) + 11u);
    }
    key[0] |= 0x80;
    key.back() |= 0x01;
    return key;
}

Bytes padded_pan_10(const Bytes& pan) {
    Bytes result = pan;
    while (result.size() < 10) {
        result.push_back(0xFF);
    }
    if (result.size() > 10) {
        result.resize(10);
    }
    return result;
}

struct Fixture {
    Bytes static_tlvs;
    Bytes generate_ac_tlvs;
    emv::CaPublicKey ca;
    Bytes issuer_modulus;
    Bytes icc_modulus;
    Bytes issuer_remainder;
    Bytes icc_remainder;
    Bytes exponent;
    Bytes pan;
    Bytes aip;
    Bytes un;
    Bytes pdol_data;
    Bytes cdol_data;
    Bytes issuer_recovered;
    Bytes icc_recovered;
    Bytes sdad_recovered;
};

Fixture make_fixture(const Bytes& sat_list = Bytes{0x82}) {
    constexpr std::size_t ca_modulus_size = 192;
    constexpr std::size_t issuer_modulus_size = 176;
    constexpr std::size_t icc_modulus_size = 160;

    const Bytes exponent = bytes({0x01, 0x00, 0x01});
    const Bytes un = bytes({0x11, 0x22, 0x33, 0x44});
    const Bytes pan = bytes({0x41, 0x11, 0x11, 0x11,
                             0x11, 0x11, 0x11, 0x11});
    const Bytes issuer_identifier = bytes({0x41, 0x11, 0x11, 0x11});
    const Bytes aip = bytes({0x01, 0x00});
    const Bytes expiry = bytes({0x12, 0x30});
    const Bytes issuer_serial = bytes({0x01, 0x02, 0x03});
    const Bytes icc_serial = bytes({0x11, 0x22, 0x33});

    const Bytes ca_modulus = deterministic_key(ca_modulus_size, 0x90);
    const Bytes issuer_modulus =
        deterministic_key(issuer_modulus_size, 0x42);
    const Bytes icc_modulus = deterministic_key(icc_modulus_size, 0x17);

    const std::size_t issuer_key_field = ca_modulus_size - 36;
    const Bytes issuer_remainder(
        issuer_modulus.begin() +
            static_cast<std::ptrdiff_t>(issuer_key_field),
        issuer_modulus.end());

    const std::size_t icc_key_field = issuer_modulus_size - 42;
    const Bytes icc_remainder(
        icc_modulus.begin() + static_cast<std::ptrdiff_t>(icc_key_field),
        icc_modulus.end());

    const Bytes issuer_hash_input =
        emv::concat(issuer_remainder, exponent);
    const Bytes issuer_digest = sha1(issuer_hash_input);

    Bytes issuer_recovered;
    issuer_recovered.push_back(0x6A);
    issuer_recovered.push_back(0x02);
    issuer_recovered.insert(issuer_recovered.end(), issuer_identifier.begin(),
                            issuer_identifier.end());
    issuer_recovered.insert(issuer_recovered.end(), expiry.begin(),
                            expiry.end());
    issuer_recovered.insert(issuer_recovered.end(),
                            issuer_serial.begin(), issuer_serial.end());
    issuer_recovered.push_back(0x01);
    issuer_recovered.push_back(0x01);
    issuer_recovered.push_back(
        static_cast<std::uint8_t>(issuer_modulus_size));
    issuer_recovered.push_back(
        static_cast<std::uint8_t>(exponent.size()));

    Bytes issuer_key_part(
        issuer_modulus.begin(),
        issuer_modulus.begin() +
            static_cast<std::ptrdiff_t>(issuer_key_field));
    issuer_recovered.insert(issuer_recovered.end(), issuer_key_part.begin(),
                            issuer_key_part.end());
    issuer_recovered.insert(issuer_recovered.end(), issuer_digest.begin(),
                            issuer_digest.end());
    issuer_recovered.push_back(0xBC);

    const Bytes pan_field = padded_pan_10(pan);
    const Bytes icc_static_data = aip;
    const Bytes icc_hash_input =
        emv::concat({&icc_remainder, &exponent, &icc_static_data});
    const Bytes icc_digest = sha1(icc_hash_input);

    Bytes icc_recovered;
    icc_recovered.push_back(0x6A);
    icc_recovered.push_back(0x04);
    icc_recovered.insert(icc_recovered.end(), pan_field.begin(),
                         pan_field.end());
    icc_recovered.insert(icc_recovered.end(), expiry.begin(), expiry.end());
    icc_recovered.insert(icc_recovered.end(),
                         icc_serial.begin(), icc_serial.end());
    icc_recovered.push_back(0x01);
    icc_recovered.push_back(0x01);
    icc_recovered.push_back(
        static_cast<std::uint8_t>(icc_modulus_size));
    icc_recovered.push_back(static_cast<std::uint8_t>(exponent.size()));

    Bytes icc_key_part(
        icc_modulus.begin(),
        icc_modulus.begin() + static_cast<std::ptrdiff_t>(icc_key_field));
    icc_recovered.insert(icc_recovered.end(), icc_key_part.begin(),
                         icc_key_part.end());
    icc_recovered.insert(icc_recovered.end(), icc_digest.begin(),
                         icc_digest.end());
    icc_recovered.push_back(0xBC);

    const Bytes pdol_data =
        bytes({0x01, 0x02, 0x03, 0x04, 0x11, 0x22, 0x33, 0x44});
    const Bytes cdol_data =
        bytes({0xAA, 0xBB, 0xCC, 0xDD, 0x11, 0x22, 0x33, 0x44});
    const Bytes cid = bytes({0x80});
    const Bytes ac = bytes({0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04});

    const Bytes sdad_signature = bytes({0xC0});
    Bytes gen_children;
    auto append_gen = [&gen_children](const Bytes& tag, const Bytes& value) {
        const Bytes encoded = emv::encode_tlv(tag, value);
        gen_children.insert(gen_children.end(), encoded.begin(),
                            encoded.end());
    };
    append_gen(bytes({0x9F, 0x27}), cid);
    append_gen(bytes({0x9F, 0x36}), bytes({0x00, 0x1F}));
    append_gen(bytes({0x9F, 0x10}),
               bytes({0x0F, 0x10, 0xA0, 0x40, 0x03, 0x22, 0x30, 0x00}));
    append_gen(bytes({0x9F, 0x26}), ac);
    append_gen(bytes({0x9F, 0x37}), un);
    append_gen(bytes({0x9F, 0x4B}), sdad_signature);
    const Bytes gen_without_sdad =
        emv::encode_tlv(bytes({0x77}), gen_children);

    auto transaction_input = emv::build_cda_transaction_hash_input(
        pdol_data, cdol_data, Bytes{}, gen_without_sdad);
    if (!transaction_input.ok()) {
        std::cerr << "failed to build transaction fixture\n";
        std::exit(2);
    }
    const Bytes transaction_hash = sha1(transaction_input.value);

    constexpr std::size_t dynamic_length = 38;
    Bytes sdad_recovered;
    sdad_recovered.push_back(0x6A);
    sdad_recovered.push_back(0x05);
    sdad_recovered.push_back(0x01);
    sdad_recovered.push_back(
        static_cast<std::uint8_t>(dynamic_length));
    sdad_recovered.push_back(0x08);
    const Bytes icc_dynamic_number =
        bytes({0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80});
    sdad_recovered.insert(sdad_recovered.end(),
                          icc_dynamic_number.begin(),
                          icc_dynamic_number.end());
    sdad_recovered.insert(sdad_recovered.end(), cid.begin(), cid.end());
    sdad_recovered.insert(sdad_recovered.end(), ac.begin(), ac.end());
    sdad_recovered.insert(sdad_recovered.end(), transaction_hash.begin(),
                          transaction_hash.end());
    const std::size_t pad_length =
        icc_modulus_size - dynamic_length - 25;
    sdad_recovered.insert(sdad_recovered.end(), pad_length, 0xBB);
    const std::size_t hash_start = sdad_recovered.size();
    sdad_recovered.resize(hash_start + 20, 0x00);
    sdad_recovered.push_back(0xBC);

    Bytes sdad_hash_input(
        sdad_recovered.begin() + 1,
        sdad_recovered.begin() + static_cast<std::ptrdiff_t>(hash_start));
    sdad_hash_input.insert(sdad_hash_input.end(), un.begin(), un.end());
    const Bytes sdad_digest = sha1(sdad_hash_input);
    std::copy(sdad_digest.begin(), sdad_digest.end(),
              sdad_recovered.begin() + static_cast<std::ptrdiff_t>(hash_start));

    const Bytes issuer_cert_signature = bytes({0xAA});
    const Bytes icc_cert_signature = bytes({0xBB});
    const Bytes sdad_signature_value = bytes({0xC0});

    Bytes static_tlvs;
    auto append = [&static_tlvs](const Bytes& tag, const Bytes& value) {
        const Bytes encoded = emv::encode_tlv(tag, value);
        static_tlvs.insert(static_tlvs.end(), encoded.begin(), encoded.end());
    };
    append(bytes({0x4F}), bytes({0xA0, 0x00, 0x00, 0x00, 0x03,
                                0x01, 0x01, 0x01}));
    append(bytes({0x8F}), bytes({0x01}));
    append(bytes({0x5A}), pan);
    append(bytes({0x82}), aip);
    append(bytes({0x9F, 0x4A}), sat_list);
    append(bytes({0x90}), issuer_cert_signature);
    append(bytes({0x92}), issuer_remainder);
    append(bytes({0x9F, 0x32}), exponent);
    append(bytes({0x9F, 0x46}), icc_cert_signature);
    append(bytes({0x9F, 0x48}), icc_remainder);
    append(bytes({0x9F, 0x47}), exponent);

    Bytes generate_children;
    auto append_generate = [&generate_children](const Bytes& tag,
                                                const Bytes& value) {
        const Bytes encoded = emv::encode_tlv(tag, value);
        generate_children.insert(generate_children.end(), encoded.begin(),
                                 encoded.end());
    };
    append_generate(bytes({0x9F, 0x27}), cid);
    append_generate(bytes({0x9F, 0x36}), bytes({0x00, 0x1F}));
    append_generate(bytes({0x9F, 0x10}),
                    bytes({0x0F, 0x10, 0xA0, 0x40, 0x03, 0x22, 0x30, 0x00}));
    append_generate(bytes({0x9F, 0x26}), ac);
    append_generate(bytes({0x9F, 0x37}), un);
    append_generate(bytes({0x9F, 0x4B}), sdad_signature_value);
    const Bytes generate_ac_tlvs =
        emv::encode_tlv(bytes({0x77}), generate_children);

    emv::CaPublicKey ca;
    ca.rid = bytes({0xA0, 0x00, 0x00, 0x00, 0x03});
    ca.index = 0x01;
    ca.key.modulus = ca_modulus;
    ca.key.exponent = exponent;

    Fixture fixture;
    fixture.static_tlvs = static_tlvs;
    fixture.generate_ac_tlvs = generate_ac_tlvs;
    fixture.ca = ca;
    fixture.issuer_modulus = issuer_modulus;
    fixture.icc_modulus = icc_modulus;
    fixture.issuer_remainder = issuer_remainder;
    fixture.icc_remainder = icc_remainder;
    fixture.exponent = exponent;
    fixture.pan = pan;
    fixture.aip = aip;
    fixture.un = un;
    fixture.pdol_data = pdol_data;
    fixture.cdol_data = cdol_data;
    fixture.issuer_recovered = issuer_recovered;
    fixture.icc_recovered = icc_recovered;
    fixture.sdad_recovered = sdad_recovered;
    return fixture;
}

emv::RsaRecoverFunction recover_for(const Fixture& fixture) {
    return [issuer = fixture.issuer_recovered,
            icc = fixture.icc_recovered,
            sdad = fixture.sdad_recovered](
               const emv::RsaPublicKey&, const Bytes& signature) {
        if (signature.size() == 1 && signature[0] == 0xAA) {
            return issuer;
        }
        if (signature.size() == 1 && signature[0] == 0xBB) {
            return icc;
        }
        if (signature.size() == 1 && signature[0] == 0xC0) {
            return sdad;
        }
        return Bytes{};
    };
}

emv::OdaRequest request_for(const Fixture& fixture) {
    emv::OdaRequest request;
    request.static_tlvs = fixture.static_tlvs;
    request.generate_ac_tlvs = fixture.generate_ac_tlvs;
    request.pdol_data = fixture.pdol_data;
    request.cdol_data = fixture.cdol_data;
    request.unpredictable_number = fixture.un;
    request.now_ms = 1000;
    request.today = emv::EmvDate{2026, 12};
    return request;
}

void test_strict_tlv() {
    {
        const Bytes input = emv::encode_tlv(
            bytes({0x9F, 0x37}), bytes({0x11, 0x22, 0x33, 0x44}));
        auto parsed = emv::parse_ber_tlv(input);
        check(parsed.ok() && parsed.value.size() == 1,
              "valid two-byte EMV tag parses");
    }
    {
        const Bytes input =
            emv::concat(emv::encode_tlv(bytes({0x90}), bytes({0x01})),
                        emv::encode_tlv(bytes({0x90}), bytes({0x02})));
        auto parsed = emv::parse_ber_tlv(input);
        check_code(parsed.status, emv::ErrorCode::DuplicateTag,
                   "duplicate 90 in one scope is rejected");
    }
    {
        const Bytes first = emv::encode_tlv(bytes({0x5A}), bytes({0x01}));
        const Bytes second = emv::encode_tlv(bytes({0x5A}), bytes({0x02}));
        const Bytes input =
            emv::encode_tlv(bytes({0x70}), emv::concat(first, second));
        auto parsed = emv::parse_ber_tlv(input);
        check_code(parsed.status, emv::ErrorCode::DuplicateTag,
                   "duplicate 5A inside a template is rejected");
    }
    for (const Bytes& tag : {bytes({0x9F, 0x46}), bytes({0x9F, 0x4B}),
                             bytes({0x9F, 0x26}), bytes({0x5A})}) {
        const Bytes input =
            emv::concat(emv::encode_tlv(tag, bytes({0x01})),
                        emv::encode_tlv(tag, bytes({0x02})));
        auto parsed = emv::parse_ber_tlv(input);
        check_code(parsed.status, emv::ErrorCode::DuplicateTag,
                   "duplicate critical tag " + emv::hex(tag) +
                       " is rejected");
    }
    {
        const Bytes input = bytes({0x5A, 0x81, 0x02, 0x12, 0x34});
        auto parsed = emv::parse_ber_tlv(input);
        check_code(parsed.status, emv::ErrorCode::NonMinimalLength,
                   "0x81 non-minimal length is rejected");
    }
    {
        const Bytes input = bytes({0x5A, 0x82, 0x00, 0x02, 0x12, 0x34});
        auto parsed = emv::parse_ber_tlv(input);
        check_code(parsed.status, emv::ErrorCode::NonMinimalLength,
                   "0x82 non-minimal length is rejected");
    }
    {
        const Bytes input = bytes({0x5A, 0x80, 0x00, 0x00});
        auto parsed = emv::parse_ber_tlv(input);
        check_code(parsed.status, emv::ErrorCode::UnsupportedLength,
                   "indefinite length 0x80 is rejected");
    }
    {
        const Bytes input = bytes({0x9F, 0x00, 0x01, 0x00});
        auto parsed = emv::parse_ber_tlv(input);
        check_code(parsed.status, emv::ErrorCode::NonMinimalTag,
                   "non-minimal multi-byte tag is rejected");
    }
    {
        const Bytes input = bytes({0x9F, 0x81, 0x81, 0x01, 0x00});
        auto parsed = emv::parse_ber_tlv(input);
        check_code(parsed.status, emv::ErrorCode::UnsupportedTagEncoding,
                   "tag longer than three bytes is rejected");
    }
    {
        const Bytes input = bytes({0x9F, 0x81, 0x00, 0x01, 0x00});
        auto parsed = emv::parse_ber_tlv(input);
        check(parsed.ok(), "three-byte tag with minimal continuation is "
                           "accepted");
    }
    {
        const Bytes input = bytes({0xB0, 0x03, 0x90, 0x01, 0x00});
        auto parsed = emv::parse_ber_tlv(input);
        check_code(parsed.status, emv::ErrorCode::InvalidTagForm,
                   "constructed form of critical tag 90 is rejected");
    }
    {
        const Bytes input =
            bytes({0xBF, 0x46, 0x04, 0x9F, 0x46, 0x01, 0x00});
        auto parsed = emv::parse_ber_tlv(input);
        check_code(parsed.status, emv::ErrorCode::InvalidTagForm,
                   "constructed form of critical tag 9F46 is rejected");
    }
    {
        const Bytes input = bytes({0x5A, 0x83, 0x00, 0x00, 0x01, 0x00});
        auto parsed = emv::parse_ber_tlv(input);
        check_code(parsed.status, emv::ErrorCode::UnsupportedLength,
                   "0x83 length form is rejected");
    }
    {
        Bytes value = repeated(200, 0x55);
        const Bytes input = emv::encode_tlv(bytes({0x5A}), value);
        auto parsed = emv::parse_ber_tlv(input);
        check(parsed.ok() && parsed.value[0].value == value,
              "minimal 0x82 length for a 200-byte value is accepted");
    }
}

void test_hash_fixture() {
    check(emv::hex(sha1(bytes({'a', 'b', 'c'}))) ==
              "A9993E364706816ABA3E25717850C26C9CD0D89D",
          "test-side SHA-1 implementation matches the published vector");
}

void test_legal_chain_and_cda() {
    Fixture fixture = make_fixture();
    emv::OdaVerifier verifier(fixture.ca, recover_for(fixture), test_hash());
    emv::UnpredictableNumberStore store(8);
    const emv::Status issued =
        store.issue(fixture.un, 1000, 60000);
    check(issued.ok(), "terminal issues a four-byte UN");

    auto result = verifier.verify(request_for(fixture), store);
    check(result.ok(), "valid CA->Issuer->ICC chain and CDA transaction");
    if (!result.ok()) {
        std::cout << "       " << result.status.message << '\n';
    }
    check(result.ok() &&
              result.value.issuer.key.modulus.size() ==
                  fixture.issuer_modulus.size(),
          "issuer public key modulus is reconstructed");
    check(result.ok() &&
              result.value.icc.key.modulus.size() ==
                  fixture.icc_modulus.size(),
          "ICC public key modulus is reconstructed");
}

void test_downgrade_rejected() {
    Fixture fixture = make_fixture();
    emv::OdaVerifier verifier(fixture.ca, recover_for(fixture), test_hash());
    emv::UnpredictableNumberStore store(8);
    check(store.issue(fixture.un, 1000, 60000).ok(),
          "UN issued before downgrade test");

    emv::OdaRequest request = request_for(fixture);
    emv::OdaPolicy policy;
    policy.method = emv::OdaMethod::Sda;
    auto result = verifier.verify(request, store, policy);
    check_code(result.status, emv::ErrorCode::OdaDowngrade,
               "AIP CDA capability rejects SDA downgrade");
}

void test_missing_aip_in_sat() {
    Fixture fixture = make_fixture(Bytes{});
    emv::OdaVerifier verifier(fixture.ca, recover_for(fixture), test_hash());
    emv::UnpredictableNumberStore store(8);
    check(store.issue(fixture.un, 1000, 60000).ok(),
          "UN issued before 9F4A test");

    auto result = verifier.verify(request_for(fixture), store);
    check_code(result.status, emv::ErrorCode::AipNotAuthenticated,
               "9F4A without AIP tag 82 is rejected");
}

void test_un_replay() {
    Fixture fixture = make_fixture();
    emv::OdaVerifier verifier(fixture.ca, recover_for(fixture), test_hash());
    emv::UnpredictableNumberStore store(8);
    check(store.issue(fixture.un, 1000, 60000).ok(),
          "UN issued before replay test");

    auto first = verifier.verify(request_for(fixture), store);
    check(first.ok(), "first CDA verification succeeds");

    auto replay = verifier.verify(request_for(fixture), store);
    check_code(replay.status, emv::ErrorCode::UnpredictableNumberReplay,
               "replaying the same 9F37 is rejected");
}

void test_un_mismatch_and_expiry() {
    Fixture fixture = make_fixture();
    emv::OdaVerifier verifier(fixture.ca, recover_for(fixture), test_hash());
    emv::UnpredictableNumberStore store(8);
    check(store.issue(fixture.un, 1000, 100).ok(),
          "UN with short TTL is issued");

    emv::OdaRequest request = request_for(fixture);
    request.now_ms = 1200;
    auto expired = verifier.verify(request, store);
    check_code(expired.status, emv::ErrorCode::UnpredictableNumberExpired,
               "expired issued UN is rejected");

    emv::UnpredictableNumberStore second_store(8);
    check(second_store.issue(fixture.un, 1000, 60000).ok(),
          "UN issued for mismatch test");
    emv::OdaRequest mismatch = request_for(fixture);
    mismatch.unpredictable_number = bytes({0x99, 0x88, 0x77, 0x66});
    auto result = verifier.verify(mismatch, second_store);
    check_code(result.status, emv::ErrorCode::UnpredictableNumberMismatch,
               "response 9F37 must equal the issued UN");
}

void test_transaction_hash_binding() {
    Fixture fixture = make_fixture();
    emv::OdaVerifier verifier(fixture.ca, recover_for(fixture), test_hash());
    emv::UnpredictableNumberStore store(8);
    check(store.issue(fixture.un, 1000, 60000).ok(),
          "UN issued before PDOL binding test");

    emv::OdaRequest request = request_for(fixture);
    request.pdol_data[0] = static_cast<std::uint8_t>(
        request.pdol_data[0] ^ 0x01);
    auto result = verifier.verify(request, store);
    check_code(result.status, emv::ErrorCode::TransactionHashMismatch,
               "changed PDOL input breaks the CDA transaction hash code");
}

void test_certificate_hash_mismatch() {
    Fixture fixture = make_fixture();
    Bytes corrupted = fixture.issuer_recovered;
    corrupted[corrupted.size() - 2] ^= 0x01;

    auto recover = [issuer = corrupted, icc = fixture.icc_recovered,
                    sdad = fixture.sdad_recovered](
                       const emv::RsaPublicKey&, const Bytes& signature) {
        if (signature.size() == 1 && signature[0] == 0xAA) {
            return issuer;
        }
        if (signature.size() == 1 && signature[0] == 0xBB) {
            return icc;
        }
        if (signature.size() == 1 && signature[0] == 0xC0) {
            return sdad;
        }
        return Bytes{};
    };

    emv::OdaRequest request = request_for(fixture);
    emv::OdaVerifier verifier(fixture.ca, recover, test_hash());
    emv::UnpredictableNumberStore store(8);
    check(store.issue(fixture.un, 1000, 60000).ok(),
          "UN issued before certificate hash test");
    auto result = verifier.verify(request, store);
    check_code(result.status, emv::ErrorCode::CertificateHashMismatch,
               "corrupted issuer certificate hash is rejected");
}

}  // namespace

int main() {
    test_hash_fixture();
    test_strict_tlv();
    test_legal_chain_and_cda();
    test_downgrade_rejected();
    test_missing_aip_in_sat();
    test_un_replay();
    test_un_mismatch_and_expiry();
    test_transaction_hash_binding();
    test_certificate_hash_mismatch();

    if (failures != 0) {
        std::cout << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "all tests passed\n";
    return 0;
}
