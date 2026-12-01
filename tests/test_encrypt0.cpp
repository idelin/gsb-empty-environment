#include "cose/encrypt0.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;

struct TestContext {
    int failures = 0;

    void check(
        bool condition,
        const char* expression,
        const char* file,
        int line) {
        if (condition) {
            return;
        }
        ++failures;
        std::fprintf(
            stderr,
            "%s:%d: check failed: %s\n",
            file,
            line,
            expression);
    }
};

#define CHECK(context, expression) \
    (context).check((expression), #expression, __FILE__, __LINE__)

Bytes bytes(std::initializer_list<int> values) {
    Bytes output;
    output.reserve(values.size());
    for (const int value : values) {
        output.push_back(static_cast<std::uint8_t>(value));
    }
    return output;
}

void append(Bytes& destination, const Bytes& source) {
    destination.insert(destination.end(), source.begin(), source.end());
}

void append_head(Bytes& output, std::uint8_t major_type, std::uint64_t value) {
    if (value < 24U) {
        output.push_back(static_cast<std::uint8_t>(
            (static_cast<unsigned>(major_type) << 5U) |
            static_cast<unsigned>(value)));
        return;
    }
    if (value <= 0xffU) {
        output.push_back(static_cast<std::uint8_t>(
            (static_cast<unsigned>(major_type) << 5U) | 24U));
        output.push_back(static_cast<std::uint8_t>(value));
        return;
    }
    if (value <= 0xffffU) {
        output.push_back(static_cast<std::uint8_t>(
            (static_cast<unsigned>(major_type) << 5U) | 25U));
        output.push_back(static_cast<std::uint8_t>(value >> 8U));
        output.push_back(static_cast<std::uint8_t>(value));
        return;
    }
    output.push_back(static_cast<std::uint8_t>(
        (static_cast<unsigned>(major_type) << 5U) | 26U));
    for (int shift = 24; shift >= 0; shift -= 8) {
        output.push_back(static_cast<std::uint8_t>(
            value >> static_cast<unsigned>(shift)));
    }
}

Bytes bstr(const Bytes& value) {
    Bytes output;
    append_head(output, 2U, static_cast<std::uint64_t>(value.size()));
    append(output, value);
    return output;
}

Bytes cose_encrypt0(
    const Bytes& protected_header,
    const Bytes& unprotected_header,
    const Bytes& ciphertext,
    bool use_tag = true) {
    Bytes output;
    if (use_tag) {
        output.push_back(0xd0U);
    }
    output.push_back(0x83U);
    append(output, bstr(protected_header));
    append(output, unprotected_header);
    append(output, bstr(ciphertext));
    return output;
}

bool view_equals(cose::ByteView view, const Bytes& expected) {
    if (view.size != expected.size()) {
        return false;
    }
    if (expected.empty()) {
        return true;
    }
    return std::memcmp(view.data, expected.data(), expected.size()) == 0;
}

struct CallbackState {
    cose::Algorithm expected_algorithm = cose::Algorithm::a256gcm;
    Bytes expected_key_id;
    Bytes expected_nonce;
    Bytes expected_aad;
    Bytes expected_ciphertext;
    Bytes plaintext;
    int calls = 0;
    bool force_failure = false;
    bool argument_mismatch = false;
    std::string mismatch;

    void mismatch_argument(const char* name) {
        argument_mismatch = true;
        mismatch = name;
    }
};

bool fake_decrypt(
    void* raw_context,
    const cose::AeadDecryptRequest& request,
    Bytes& plaintext,
    std::string& error_message) {
    auto& context = *static_cast<CallbackState*>(raw_context);
    ++context.calls;

    if (request.algorithm != context.expected_algorithm) {
        context.mismatch_argument("algorithm");
    }
    if (!view_equals(request.key_id, context.expected_key_id)) {
        context.mismatch_argument("kid");
    }
    if (!view_equals(request.nonce, context.expected_nonce)) {
        context.mismatch_argument("nonce");
    }
    if (!view_equals(request.aad, context.expected_aad)) {
        context.mismatch_argument("aad");
    }
    if (!view_equals(request.ciphertext, context.expected_ciphertext)) {
        context.mismatch_argument("ciphertext");
    }

    if (context.force_failure || context.argument_mismatch) {
        error_message = context.mismatch;
        return false;
    }

    plaintext = context.plaintext;
    return true;
}

Bytes expected_enc_structure(
    const Bytes& protected_header,
    const Bytes& external_aad) {
    static constexpr char context[] = "Encrypt0";
    Bytes output;
    output.push_back(0x83U);
    append_head(output, 3U, sizeof(context) - 1U);
    append(
        output,
        Bytes(
            reinterpret_cast<const std::uint8_t*>(context),
            reinterpret_cast<const std::uint8_t*>(context) +
                sizeof(context) - 1U));
    append(output, bstr(protected_header));
    append(output, bstr(external_aad));
    return output;
}

const Bytes kNonce = bytes(
    {0x00, 0x01, 0x02, 0x03, 0x04, 0x05,
     0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b});
const Bytes kCiphertext = bytes({0xde, 0xad, 0xbe, 0xef});
const Bytes kExternalAad = bytes(
    {0x76, 0x32, 0x78, 0x2d, 0x61, 0x61, 0x64});

Bytes protected_a256gcm() {
    Bytes protected_header = bytes(
        {0xa2, 0x01, 0x03, 0x05, 0x4c});
    append(protected_header, kNonce);
    return protected_header;
}

void test_valid_tagged_a256gcm(TestContext& context) {
    const Bytes protected_header = protected_a256gcm();
    const Bytes message =
        cose_encrypt0(protected_header, bytes({0xa0}), kCiphertext);

    const Bytes expected_aad = bytes(
        {0x83, 0x68, 0x45, 0x6e, 0x63, 0x72, 0x79, 0x70, 0x74, 0x30, 0x51,
         0xa2, 0x01, 0x03, 0x05, 0x4c, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05,
         0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b,
         0x47, 0x76, 0x32, 0x78, 0x2d, 0x61, 0x61, 0x64});

    CallbackState callback_state;
    callback_state.expected_algorithm = cose::Algorithm::a256gcm;
    callback_state.expected_nonce = kNonce;
    callback_state.expected_aad = expected_aad;
    callback_state.expected_ciphertext = kCiphertext;
    callback_state.plaintext = bytes({0xca, 0xfe});

    cose::Encrypt0Verifier verifier;
    const cose::VerifyResult result = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(kExternalAad),
        fake_decrypt,
        &callback_state);

    CHECK(context, result.ok());
    CHECK(context, result.plaintext == callback_state.plaintext);
    CHECK(context, callback_state.calls == 1);
    CHECK(context, !callback_state.argument_mismatch);
    CHECK(
        context,
        verifier.nonce_guard().observed_count(
            cose::ByteView(),
            cose::Algorithm::a256gcm) == 1U);
}

void test_valid_untagged_chacha20_with_kid(TestContext& context) {
    const Bytes kid = bytes({0x01, 0x02});
    Bytes protected_header = bytes({0xa3, 0x01, 0x18, 0x18, 0x04, 0x42});
    append(protected_header, kid);
    protected_header.push_back(0x05U);
    protected_header.push_back(0x4cU);
    append(protected_header, kNonce);

    const Bytes unprotected_header = bytes({0xa0});
    const Bytes ciphertext = bytes({0x10, 0x20, 0x30});
    const Bytes message =
        cose_encrypt0(protected_header, unprotected_header, ciphertext, false);
    const Bytes external_aad = bytes({0xaa, 0x55});

    CallbackState callback_state;
    callback_state.expected_algorithm = cose::Algorithm::chacha20_poly1305;
    callback_state.expected_key_id = kid;
    callback_state.expected_nonce = kNonce;
    callback_state.expected_aad =
        expected_enc_structure(protected_header, external_aad);
    callback_state.expected_ciphertext = ciphertext;
    callback_state.plaintext = bytes({0x99});

    cose::Encrypt0Verifier verifier;
    const cose::VerifyResult result = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(external_aad),
        fake_decrypt,
        &callback_state);

    CHECK(context, result.ok());
    CHECK(context, !callback_state.argument_mismatch);
    CHECK(context, callback_state.calls == 1);
}

void test_reject_algorithm_in_unprotected_header(TestContext& context) {
    const Bytes protected_header = bytes({0xa1, 0x05, 0x4c}) ;
    Bytes protected_with_nonce = protected_header;
    append(protected_with_nonce, kNonce);
    const Bytes message =
        cose_encrypt0(protected_with_nonce, bytes({0xa1, 0x01, 0x03}), kCiphertext);

    CallbackState callback_state;
    cose::Encrypt0Verifier verifier;
    const cose::VerifyResult result = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(),
        fake_decrypt,
        &callback_state);

    CHECK(context, result.code == cose::ErrorCode::algorithm_unprotected);
    CHECK(context, callback_state.calls == 0);
}

void test_reject_header_conflict(TestContext& context) {
    const Bytes protected_header = protected_a256gcm();
    Bytes unprotected_header = bytes({0xa1, 0x05, 0x4c});
    append(
        unprotected_header,
        bytes(
            {0x0c, 0x0d, 0x0e, 0x0f, 0x10, 0x11,
             0x12, 0x13, 0x14, 0x15, 0x16, 0x17}));
    const Bytes message =
        cose_encrypt0(protected_header, unprotected_header, kCiphertext);

    CallbackState callback_state;
    cose::Encrypt0Verifier verifier;
    const cose::VerifyResult result = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(),
        fake_decrypt,
        &callback_state);

    CHECK(context, result.code == cose::ErrorCode::duplicate_header);
    CHECK(context, callback_state.calls == 0);
}

void test_reject_unknown_critical_header(TestContext& context) {
    Bytes protected_header = bytes(
        {0xa3, 0x01, 0x03, 0x02, 0x81, 0x18, 0x63, 0x05, 0x4c});
    append(protected_header, kNonce);
    const Bytes message =
        cose_encrypt0(protected_header, bytes({0xa0}), kCiphertext);

    CallbackState callback_state;
    cose::Encrypt0Verifier verifier;
    const cose::VerifyResult result = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(),
        fake_decrypt,
        &callback_state);

    CHECK(context, result.code == cose::ErrorCode::critical_unknown);
    CHECK(context, callback_state.calls == 0);
}

void test_accept_known_critical_header(TestContext& context) {
    Bytes protected_header = bytes(
        {0xa3, 0x01, 0x03, 0x02, 0x81, 0x01, 0x05, 0x4c});
    append(protected_header, kNonce);
    const Bytes message =
        cose_encrypt0(protected_header, bytes({0xa0}), kCiphertext);

    CallbackState callback_state;
    callback_state.expected_nonce = kNonce;
    callback_state.expected_aad =
        expected_enc_structure(protected_header, Bytes());
    callback_state.expected_ciphertext = kCiphertext;
    callback_state.plaintext = bytes({0x33});

    cose::Encrypt0Verifier verifier;
    const cose::VerifyResult result = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(),
        fake_decrypt,
        &callback_state);

    CHECK(context, result.ok());
    CHECK(context, callback_state.calls == 1);
}

void test_reject_critical_in_unprotected_header(TestContext& context) {
    const Bytes protected_header = protected_a256gcm();
    const Bytes message = cose_encrypt0(
        protected_header,
        bytes({0xa1, 0x02, 0x81, 0x01}),
        kCiphertext);

    CallbackState callback_state;
    cose::Encrypt0Verifier verifier;
    const cose::VerifyResult result = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(),
        fake_decrypt,
        &callback_state);

    CHECK(context, result.code == cose::ErrorCode::critical_in_unprotected);
    CHECK(context, callback_state.calls == 0);
}

void test_reject_empty_critical_header(TestContext& context) {
    Bytes protected_header = bytes(
        {0xa3, 0x01, 0x03, 0x02, 0x80, 0x05, 0x4c});
    append(protected_header, kNonce);
    const Bytes message =
        cose_encrypt0(protected_header, bytes({0xa0}), kCiphertext);

    CallbackState callback_state;
    cose::Encrypt0Verifier verifier;
    const cose::VerifyResult result = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(),
        fake_decrypt,
        &callback_state);

    CHECK(context, result.code == cose::ErrorCode::critical_invalid);
    CHECK(context, callback_state.calls == 0);
}

void test_reject_duplicate_nonce(TestContext& context) {
    const Bytes protected_header = protected_a256gcm();
    const Bytes message =
        cose_encrypt0(protected_header, bytes({0xa0}), kCiphertext);

    CallbackState callback_state;
    callback_state.expected_nonce = kNonce;
    callback_state.expected_aad = expected_enc_structure(
        protected_header,
        Bytes());
    callback_state.expected_ciphertext = kCiphertext;
    callback_state.plaintext = bytes({0x42});

    cose::Encrypt0Verifier verifier;
    const cose::VerifyResult first = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(),
        fake_decrypt,
        &callback_state);
    const cose::VerifyResult second = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(),
        fake_decrypt,
        &callback_state);

    CHECK(context, first.ok());
    CHECK(context, second.code == cose::ErrorCode::nonce_reused);
    CHECK(context, callback_state.calls == 1);
}

void test_reject_duplicate_map_key(TestContext& context) {
    Bytes protected_header = bytes(
        {0xa3, 0x01, 0x03, 0x01, 0x03, 0x05, 0x4c});
    append(protected_header, kNonce);
    const Bytes message =
        cose_encrypt0(protected_header, bytes({0xa0}), kCiphertext);

    CallbackState callback_state;
    cose::Encrypt0Verifier verifier;
    const cose::VerifyResult result = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(),
        fake_decrypt,
        &callback_state);

    CHECK(context, result.code == cose::ErrorCode::non_canonical_cbor);
    CHECK(context, callback_state.calls == 0);
}

void test_reject_non_shortest_integer(TestContext& context) {
    Bytes protected_header = bytes(
        {0xa2, 0x01, 0x18, 0x03, 0x05, 0x4c});
    append(protected_header, kNonce);
    const Bytes message =
        cose_encrypt0(protected_header, bytes({0xa0}), kCiphertext);

    CallbackState callback_state;
    cose::Encrypt0Verifier verifier;
    const cose::VerifyResult result = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(),
        fake_decrypt,
        &callback_state);

    CHECK(context, result.code == cose::ErrorCode::non_canonical_cbor);
    CHECK(context, callback_state.calls == 0);
}

void test_reject_non_shortest_length(TestContext& context) {
    const Bytes protected_header = protected_a256gcm();
    Bytes message = bytes({0x83, 0x58, 0x11});
    append(message, protected_header);
    message.push_back(0xa0U);
    append(message, bstr(kCiphertext));

    CallbackState callback_state;
    cose::Encrypt0Verifier verifier;
    const cose::VerifyResult result = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(),
        fake_decrypt,
        &callback_state);

    CHECK(context, result.code == cose::ErrorCode::non_canonical_cbor);
    CHECK(context, callback_state.calls == 0);
}

void test_reject_indefinite_length(TestContext& context) {
    const Bytes message = bytes(
        {0x9f, 0x51, 0xa2, 0x01, 0x03, 0x05, 0x4c});
    CallbackState callback_state;
    cose::Encrypt0Verifier verifier;
    const cose::VerifyResult result = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(),
        fake_decrypt,
        &callback_state);

    CHECK(context, result.code == cose::ErrorCode::non_canonical_cbor);
    CHECK(context, callback_state.calls == 0);
}

void test_reject_unordered_map_keys(TestContext& context) {
    Bytes protected_header = bytes(
        {0xa2, 0x05, 0x4c});
    append(protected_header, kNonce);
    append(protected_header, bytes({0x01, 0x03}));
    const Bytes message =
        cose_encrypt0(protected_header, bytes({0xa0}), kCiphertext);

    CallbackState callback_state;
    cose::Encrypt0Verifier verifier;
    const cose::VerifyResult result = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(),
        fake_decrypt,
        &callback_state);

    CHECK(context, result.code == cose::ErrorCode::non_canonical_cbor);
}

void test_reject_trailing_data(TestContext& context) {
    Bytes message = cose_encrypt0(
        protected_a256gcm(),
        bytes({0xa0}),
        kCiphertext);
    message.push_back(0x00U);

    CallbackState callback_state;
    cose::Encrypt0Verifier verifier;
    const cose::VerifyResult result = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(),
        fake_decrypt,
        &callback_state);

    CHECK(context, result.code == cose::ErrorCode::trailing_data);
    CHECK(context, callback_state.calls == 0);
}

void test_reject_missing_or_truncated_iv(TestContext& context) {
    {
        const Bytes protected_header = bytes({0xa1, 0x01, 0x03});
        const Bytes message =
            cose_encrypt0(protected_header, bytes({0xa0}), kCiphertext);
        CallbackState callback_state;
        cose::Encrypt0Verifier verifier;
        const cose::VerifyResult result = verifier.verify_and_decrypt(
            cose::ByteView(message),
            cose::ByteView(),
            fake_decrypt,
            &callback_state);
        CHECK(context, result.code == cose::ErrorCode::iv_missing);
    }
    {
        Bytes protected_header = bytes({0xa2, 0x01, 0x03, 0x05, 0x48});
        append(protected_header, bytes({0, 1, 2, 3, 4, 5, 6, 7}));
        const Bytes message =
            cose_encrypt0(protected_header, bytes({0xa0}), kCiphertext);
        CallbackState callback_state;
        cose::Encrypt0Verifier verifier;
        const cose::VerifyResult result = verifier.verify_and_decrypt(
            cose::ByteView(message),
            cose::ByteView(),
            fake_decrypt,
            &callback_state);
        CHECK(context, result.code == cose::ErrorCode::iv_invalid_length);
    }
}

void test_reject_non_whitelisted_algorithm(TestContext& context) {
    Bytes protected_header = bytes(
        {0xa2, 0x01, 0x0a, 0x05, 0x4c});
    append(protected_header, kNonce);
    const Bytes message =
        cose_encrypt0(protected_header, bytes({0xa0}), kCiphertext);

    CallbackState callback_state;
    cose::Encrypt0Verifier verifier;
    const cose::VerifyResult result = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(),
        fake_decrypt,
        &callback_state);

    CHECK(context, result.code == cose::ErrorCode::algorithm_not_allowed);
    CHECK(context, callback_state.calls == 0);
}

void test_reject_cbor_depth_limit(TestContext& context) {
    Bytes protected_header = bytes(
        {0xa3, 0x01, 0x03, 0x05, 0x4c});
    append(protected_header, kNonce);
    append(protected_header, bytes({0x0a, 0x81, 0x81, 0x00}));
    const Bytes message =
        cose_encrypt0(protected_header, bytes({0xa0}), kCiphertext);

    CallbackState callback_state;
    cose::VerifyOptions options;
    options.max_cbor_depth = 2;
    cose::Encrypt0Verifier verifier(options);
    const cose::VerifyResult result = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(),
        fake_decrypt,
        &callback_state);

    CHECK(context, result.code == cose::ErrorCode::malformed_cbor);
    CHECK(context, callback_state.calls == 0);
}

void test_nonce_isolation_by_kid(TestContext& context) {
    cose::NonceReuseGuard guard;
    const std::array<std::uint8_t, 12> nonce = {
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    const Bytes kid_a = bytes({0x01});
    const Bytes kid_b = bytes({0x02});

    CHECK(
        context,
        guard.observe(
            cose::ByteView(kid_a),
            cose::Algorithm::a256gcm,
            nonce) == cose::NonceObservation::accepted);
    CHECK(
        context,
        guard.observe(
            cose::ByteView(kid_b),
            cose::Algorithm::a256gcm,
            nonce) == cose::NonceObservation::accepted);
    CHECK(
        context,
        guard.observe(
            cose::ByteView(kid_a),
            cose::Algorithm::a256gcm,
            nonce) == cose::NonceObservation::duplicate);
}

void test_nonce_limit(TestContext& context) {
    cose::NonceReuseGuard guard(1);
    const std::array<std::uint8_t, 12> first = {
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    const std::array<std::uint8_t, 12> second = {
        1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};

    CHECK(
        context,
        guard.observe(
            cose::ByteView(),
            cose::Algorithm::chacha20_poly1305,
            first) == cose::NonceObservation::accepted);
    CHECK(
        context,
        guard.observe(
            cose::ByteView(),
            cose::Algorithm::chacha20_poly1305,
            second) == cose::NonceObservation::limit_reached);
}

void test_failed_decrypt_consumes_nonce(TestContext& context) {
    const Bytes protected_header = protected_a256gcm();
    const Bytes message =
        cose_encrypt0(protected_header, bytes({0xa0}), kCiphertext);

    CallbackState callback_state;
    callback_state.expected_nonce = kNonce;
    callback_state.expected_aad = expected_enc_structure(
        protected_header,
        Bytes());
    callback_state.expected_ciphertext = kCiphertext;
    callback_state.force_failure = true;

    cose::Encrypt0Verifier verifier;
    const cose::VerifyResult failed = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(),
        fake_decrypt,
        &callback_state);
    callback_state.force_failure = false;
    callback_state.plaintext = bytes({0x01});
    const cose::VerifyResult retried = verifier.verify_and_decrypt(
        cose::ByteView(message),
        cose::ByteView(),
        fake_decrypt,
        &callback_state);

    CHECK(context, failed.code == cose::ErrorCode::aead_failed);
    CHECK(context, retried.code == cose::ErrorCode::nonce_reused);
}

struct TestCase {
    const char* name;
    void (*run)(TestContext&);
};

}  // namespace

int main() {
    const TestCase tests[] = {
        {"valid_tagged_a256gcm", test_valid_tagged_a256gcm},
        {"valid_untagged_chacha20_with_kid", test_valid_untagged_chacha20_with_kid},
        {"reject_algorithm_in_unprotected_header", test_reject_algorithm_in_unprotected_header},
        {"reject_header_conflict", test_reject_header_conflict},
        {"reject_unknown_critical_header", test_reject_unknown_critical_header},
        {"accept_known_critical_header", test_accept_known_critical_header},
        {"reject_critical_in_unprotected_header", test_reject_critical_in_unprotected_header},
        {"reject_empty_critical_header", test_reject_empty_critical_header},
        {"reject_duplicate_nonce", test_reject_duplicate_nonce},
        {"reject_duplicate_map_key", test_reject_duplicate_map_key},
        {"reject_non_shortest_integer", test_reject_non_shortest_integer},
        {"reject_non_shortest_length", test_reject_non_shortest_length},
        {"reject_indefinite_length", test_reject_indefinite_length},
        {"reject_unordered_map_keys", test_reject_unordered_map_keys},
        {"reject_trailing_data", test_reject_trailing_data},
        {"reject_missing_or_truncated_iv", test_reject_missing_or_truncated_iv},
        {"reject_non_whitelisted_algorithm", test_reject_non_whitelisted_algorithm},
        {"reject_cbor_depth_limit", test_reject_cbor_depth_limit},
        {"nonce_isolation_by_kid", test_nonce_isolation_by_kid},
        {"nonce_limit", test_nonce_limit},
        {"failed_decrypt_consumes_nonce", test_failed_decrypt_consumes_nonce},
    };

    TestContext context;
    for (const TestCase& test : tests) {
        const int before = context.failures;
        test.run(context);
        if (context.failures == before) {
            std::printf("PASS %s\n", test.name);
        } else {
            std::printf("FAIL %s\n", test.name);
        }
    }

    if (context.failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", context.failures);
        return 1;
    }
    return 0;
}
