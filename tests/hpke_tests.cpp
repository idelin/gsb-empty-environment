#include "hpke/hpke.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace hpke;

int g_checks = 0;
int g_failures = 0;

void check_impl(bool condition, const char* expression, const char* file,
                int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "CHECK failed: %s (%s:%d)\n", expression, file,
                     line);
    }
}

void check_status_impl(Status actual, Status expected, const char* expression,
                       const char* expected_text, const char* file, int line) {
    ++g_checks;
    if (actual != expected) {
        ++g_failures;
        std::fprintf(stderr,
                     "STATUS failed: %s returned %d (%s), expected %d (%s) "
                     "(%s:%d)\n",
                     expression, static_cast<int>(actual),
                     status_message(actual), static_cast<int>(expected),
                     expected_text, file, line);
    }
}

void check_size_impl(std::size_t actual, std::size_t expected,
                     const char* expression, const char* expected_text,
                     const char* file, int line) {
    ++g_checks;
    if (actual != expected) {
        ++g_failures;
        std::fprintf(stderr,
                     "SIZE failed: %s returned %zu, expected %s (%zu) "
                     "(%s:%d)\n",
                     expression, actual, expected_text, expected, file, line);
    }
}

void check_bytes_impl(const Bytes& actual, const Bytes& expected,
                      const char* expression, const char* expected_text,
                      const char* file, int line) {
    ++g_checks;
    if (actual != expected) {
        ++g_failures;
        std::fprintf(stderr, "BYTES failed: %s != %s (%s:%d)\n", expression,
                     expected_text, file, line);
    }
}

#define CHECK(condition) check_impl((condition), #condition, __FILE__, __LINE__)
#define CHECK_STATUS(expression, expected)                                  \
    check_status_impl((expression), (expected), #expression, #expected,     \
                      __FILE__, __LINE__)
#define CHECK_SIZE(expression, expected)                                    \
    check_size_impl((expression), (expected), #expression, #expected,       \
                    __FILE__, __LINE__)
#define CHECK_BYTES(expression, expected)                                   \
    check_bytes_impl((expression), (expected), #expression, #expected,      \
                     __FILE__, __LINE__)

Bytes text(const std::string& value) {
    return Bytes(value.begin(), value.end());
}

Bytes copy_view(ByteView view) {
    if (view.empty()) {
        return Bytes();
    }
    return Bytes(view.data(), view.data() + view.size());
}

void append_bytes(Bytes& target, const Bytes& source) {
    target.insert(target.end(), source.begin(), source.end());
}

std::uint64_t fnv1a(std::uint64_t state, const std::uint8_t* data,
                    std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        state ^= data[i];
        state *= 0x100000001b3ULL;
    }
    return state;
}

std::uint64_t fnv1a(std::uint64_t state, ByteView view) {
    return fnv1a(state, view.data(), view.size());
}

std::uint64_t next_random(std::uint64_t& state) {
    if (state == 0) {
        state = 0x9e3779b97f4a7c15ULL;
    }
    state ^= state << 13U;
    state ^= state >> 7U;
    state ^= state << 17U;
    return state;
}

class FakeKdf final : public Kdf {
public:
    struct ExtractCall {
        Bytes salt;
        Bytes ikm;
    };

    struct ExpandCall {
        Bytes prk;
        Bytes info;
        std::size_t length = 0;
    };

    explicit FakeKdf(std::uint16_t id, std::size_t hash_length = 0)
        : id_(id),
          hash_length_(hash_length != 0
                           ? hash_length
                           : (id == kKdfHkdfSha256
                                  ? 32
                                  : (id == kKdfHkdfSha384 ? 64 : 0))) {}

    std::uint16_t kdf_id() const noexcept override { return id_; }
    std::size_t hash_length() const noexcept override { return hash_length_; }

    bool extract(ByteView salt, ByteView ikm, MutableByteView out) override {
        ++extract_count;
        extracts.push_back(ExtractCall{copy_view(salt), copy_view(ikm)});
        if (fail_extract || out.size() != hash_length_) {
            return false;
        }

        std::uint64_t seed = 0x243f6a8885a308d3ULL;
        seed = fnv1a(seed, salt);
        seed = fnv1a(seed, ikm);
        std::uint64_t state = seed;
        for (std::size_t i = 0; i < out.size(); ++i) {
            out.data()[i] =
                static_cast<std::uint8_t>(next_random(state) >> 24U);
        }
        return true;
    }

    bool expand(ByteView prk, ByteView info, std::size_t length,
                MutableByteView out) override {
        ++expand_count;
        expands.push_back(ExpandCall{copy_view(prk), copy_view(info), length});
        if (fail_expand || out.size() != length) {
            return false;
        }

        std::uint64_t seed = 0x13198a2e03707344ULL;
        seed = fnv1a(seed, prk);
        seed = fnv1a(seed, info);
        seed ^= static_cast<std::uint64_t>(length);
        std::uint64_t state = seed;
        for (std::size_t i = 0; i < out.size(); ++i) {
            out.data()[i] =
                static_cast<std::uint8_t>(next_random(state) >> 24U);
        }
        return true;
    }

    bool fail_extract = false;
    bool fail_expand = false;
    std::size_t extract_count = 0;
    std::size_t expand_count = 0;
    std::vector<ExtractCall> extracts;
    std::vector<ExpandCall> expands;

private:
    std::uint16_t id_ = 0;
    std::size_t hash_length_ = 0;
};

class FakeAead final : public Aead {
public:
    explicit FakeAead(std::uint16_t id)
        : FakeAead(id, key_length_for_aead(id), nonce_length_for_aead(id),
                   tag_length_for_aead(id)) {}

    FakeAead(std::uint16_t id, std::size_t key_length,
             std::size_t nonce_length, std::size_t tag_length)
        : id_(id),
          key_length_(key_length),
          nonce_length_(nonce_length),
          tag_length_(tag_length) {}

    std::uint16_t aead_id() const noexcept override { return id_; }
    std::size_t key_length() const noexcept override { return key_length_; }
    std::size_t nonce_length() const noexcept override {
        return nonce_length_;
    }
    std::size_t tag_length() const noexcept override { return tag_length_; }

    bool seal(ByteView key, ByteView nonce, ByteView aad, ByteView plaintext,
              MutableByteView ciphertext, MutableByteView tag) override {
        ++seal_count;
        last_key = copy_view(key);
        last_nonce = copy_view(nonce);
        last_aad = copy_view(aad);
        if (fail_seal || key.size() != key_length_ ||
            nonce.size() != nonce_length_ || ciphertext.size() != plaintext.size() ||
            tag.size() != tag_length_) {
            return false;
        }

        std::uint64_t state = 0xa4093822299f31d0ULL;
        state = fnv1a(state, key);
        state = fnv1a(state, nonce);
        for (std::size_t i = 0; i < plaintext.size(); ++i) {
            ciphertext.data()[i] =
                static_cast<std::uint8_t>(plaintext.data()[i] ^
                                          (next_random(state) >> 24U));
        }

        const Bytes tag_value =
            make_tag(key, nonce, aad,
                     ByteView(ciphertext.data(), ciphertext.size()),
                     tag_length_);
        for (std::size_t i = 0; i < tag.size(); ++i) {
            tag.data()[i] = tag_value[i];
        }
        return true;
    }

    bool open(ByteView key, ByteView nonce, ByteView aad,
              ByteView ciphertext, ByteView tag, MutableByteView plaintext) override {
        ++open_count;
        last_key = copy_view(key);
        last_nonce = copy_view(nonce);
        last_aad = copy_view(aad);
        if (fail_open || key.size() != key_length_ ||
            nonce.size() != nonce_length_ || tag.size() != tag_length_ ||
            plaintext.size() != ciphertext.size()) {
            return false;
        }

        const Bytes expected_tag =
            make_tag(key, nonce, aad, ciphertext, tag_length_);
        bool tags_match = true;
        for (std::size_t i = 0; i < tag.size(); ++i) {
            tags_match = tags_match && (tag.data()[i] == expected_tag[i]);
        }
        if (!tags_match) {
            return false;
        }

        std::uint64_t state = 0xa4093822299f31d0ULL;
        state = fnv1a(state, key);
        state = fnv1a(state, nonce);
        for (std::size_t i = 0; i < plaintext.size(); ++i) {
            plaintext.data()[i] =
                static_cast<std::uint8_t>(ciphertext.data()[i] ^
                                          (next_random(state) >> 24U));
        }
        return true;
    }

    bool fail_seal = false;
    bool fail_open = false;
    std::size_t seal_count = 0;
    std::size_t open_count = 0;
    Bytes last_key;
    Bytes last_nonce;
    Bytes last_aad;

private:
    Bytes make_tag(ByteView key, ByteView nonce, ByteView aad,
                   ByteView ciphertext, std::size_t tag_length) const {
        Bytes tag(tag_length);
        std::uint64_t state = 0x082efa98ec4e6c89ULL;
        state = fnv1a(state, key);
        state = fnv1a(state, nonce);
        state = fnv1a(state, aad);
        state = fnv1a(state, ciphertext);
        for (std::size_t i = 0; i < tag.size(); ++i) {
            tag[i] = static_cast<std::uint8_t>(next_random(state) >> 24U);
        }
        return tag;
    }

    std::uint16_t id_ = 0;
    std::size_t key_length_ = 0;
    std::size_t nonce_length_ = 0;
    std::size_t tag_length_ = 0;
};

class FakeKem final : public Kem {
public:
    FakeKem(std::uint16_t id, std::size_t encapsulated_key_length = 32,
            std::size_t shared_secret_length = 32)
        : id_(id),
          encapsulated_key_length_(encapsulated_key_length),
          shared_secret_length_(shared_secret_length) {}

    std::uint16_t kem_id() const noexcept override { return id_; }
    std::size_t encapsulated_key_length() const noexcept override {
        return encapsulated_key_length_;
    }
    std::size_t shared_secret_length() const noexcept override {
        return shared_secret_length_;
    }

    bool auth_encap(ByteView recipient_public_key, ByteView sender_private_key,
                    MutableByteView encapsulated_key,
                    MutableByteView shared_secret) override {
        ++encap_count;
        if (fail || encapsulated_key.size() != encapsulated_key_length_ ||
            shared_secret.size() != shared_secret_length_) {
            return false;
        }
        std::uint64_t state = 0x452821e638d01377ULL;
        state = fnv1a(state, recipient_public_key);
        state = fnv1a(state, sender_private_key);
        for (std::size_t i = 0; i < encapsulated_key.size(); ++i) {
            encapsulated_key.data()[i] =
                static_cast<std::uint8_t>(next_random(state) >> 24U);
        }
        fill_shared_secret(shared_secret);
        return true;
    }

    bool auth_decap(ByteView encapsulated_key, ByteView recipient_private_key,
                    ByteView sender_public_key,
                    MutableByteView shared_secret) override {
        ++decap_count;
        if (fail || shared_secret.size() != shared_secret_length_ ||
            encapsulated_key.empty() || recipient_private_key.empty() ||
            sender_public_key.empty()) {
            return false;
        }
        fill_shared_secret(shared_secret);
        return true;
    }

    bool fail = false;
    std::size_t encap_count = 0;
    std::size_t decap_count = 0;

private:
    void fill_shared_secret(MutableByteView out) const {
        for (std::size_t i = 0; i < out.size(); ++i) {
            out.data()[i] =
                static_cast<std::uint8_t>((0x42U + 7U * i) & 0xffU);
        }
    }

    std::uint16_t id_ = 0;
    std::size_t encapsulated_key_length_ = 0;
    std::size_t shared_secret_length_ = 0;
};

Status setup_pair(FakeKdf& kdf, Aead* aead, FakeKem& kem, const Suite& suite,
                  Mode mode, ByteView info, ByteView psk, ByteView psk_id,
                  Context& sender, Context& receiver,
                  const ContextOptions& options = ContextOptions()) {
    const Bytes receiver_public_key = text("receiver-public-key");
    const Bytes sender_private_key = text("sender-private-key");
    const Bytes receiver_private_key = text("receiver-private-key");
    const Bytes sender_public_key = text("sender-public-key");

    Status status = sender.SetupSender(
        suite, mode, kdf, aead, kem, ByteView(receiver_public_key),
        ByteView(sender_private_key), info, psk, psk_id, options);
    if (status != Status::Ok) {
        return status;
    }

    return receiver.SetupReceiver(
        suite, mode, kdf, aead, kem, ByteView(sender.encapsulated_key()),
        ByteView(receiver_private_key), ByteView(sender_public_key), info, psk,
        psk_id, options);
}

void test_suite_whitelist_and_ids() {
    const Suite suite{kKemP256, kKdfHkdfSha256, kAeadAes256Gcm};
    CHECK_STATUS(validate_suite(suite), Status::Ok);
    CHECK(!is_export_only(suite));

    Suite invalid = suite;
    invalid.kem_id = 0x0011;
    CHECK_STATUS(validate_suite(invalid), Status::InvalidSuite);
    invalid = suite;
    invalid.kdf_id = 0x0003;
    CHECK_STATUS(validate_suite(invalid), Status::InvalidSuite);
    invalid = suite;
    invalid.aead_id = 0x0004;
    CHECK_STATUS(validate_suite(invalid), Status::InvalidSuite);

    const Suite export_only{kKemX25519, kKdfHkdfSha384, kAeadExportOnly};
    CHECK_STATUS(validate_suite(export_only), Status::Ok);
    CHECK(is_export_only(export_only));

    Bytes suite_id;
    CHECK_STATUS(build_suite_id(suite, suite_id), Status::Ok);
    const Bytes expected = {0x48, 0x50, 0x4b, 0x45, 0x00, 0x10,
                            0x00, 0x01, 0x00, 0x02};
    CHECK_BYTES(suite_id, expected);

    CHECK_SIZE(key_length_for_aead(kAeadAes128Gcm), 16);
    CHECK_SIZE(key_length_for_aead(kAeadAes256Gcm), 32);
    CHECK_SIZE(key_length_for_aead(kAeadChaCha20Poly1305), 32);
    CHECK_SIZE(nonce_length_for_aead(kAeadAes128Gcm), 12);
    CHECK_SIZE(tag_length_for_aead(kAeadChaCha20Poly1305), 16);
}

void test_labeled_kdf_domain_separation() {
    const Suite suite{kKemP256, kKdfHkdfSha256, kAeadAes128Gcm};
    FakeKdf kdf{kKdfHkdfSha256};

    Bytes suite_id;
    CHECK_STATUS(build_suite_id(suite, suite_id), Status::Ok);

    const Bytes salt = {0xaa, 0xbb};
    const Bytes label = text("psk_id_hash");
    const Bytes ikm = {0x10, 0x20, 0x30};
    Bytes out;
    CHECK_STATUS(LabeledExtract(suite, kdf, ByteView(salt), ByteView(label),
                                ByteView(ikm), out),
                 Status::Ok);
    CHECK_SIZE(out.size(), kdf.hash_length());
    CHECK_SIZE(kdf.extract_count, 1);

    Bytes expected_ikm = text("HPKE-v1");
    append_bytes(expected_ikm, suite_id);
    append_bytes(expected_ikm, label);
    append_bytes(expected_ikm, ikm);
    CHECK_BYTES(kdf.extracts.back().ikm, expected_ikm);
    CHECK_BYTES(kdf.extracts.back().salt, salt);

    Bytes prk(32, 0x11);
    const Bytes expand_label = text("key");
    const Bytes info = {0x01, 0x02, 0x03};
    CHECK_STATUS(LabeledExpand(suite, kdf, ByteView(prk),
                               ByteView(expand_label), ByteView(info), 32, out),
                 Status::Ok);
    CHECK_SIZE(out.size(), 32);

    Bytes expected_info = text("HPKE-v1");
    append_bytes(expected_info, suite_id);
    append_bytes(expected_info, expand_label);
    expected_info.push_back(0x00);
    expected_info.push_back(0x20);
    append_bytes(expected_info, info);
    CHECK_BYTES(kdf.expands.back().info, expected_info);

    CHECK_STATUS(LabeledExpand(suite, kdf, ByteView(prk),
                               ByteView(expand_label), ByteView(info), 8161,
                               out),
                 Status::InvalidLength);
}

void test_auth_roundtrip_and_export() {
    const Suite suite{kKemP256, kKdfHkdfSha256, kAeadAes256Gcm};
    FakeKdf kdf{kKdfHkdfSha256};
    FakeAead aead{kAeadAes256Gcm};
    FakeKem kem{kKemP256};
    const Bytes info = text("gateway-auth-info");
    Context sender;
    Context receiver;

    CHECK_STATUS(setup_pair(kdf, &aead, kem, suite, Mode::Auth, ByteView(info),
                            ByteView(), ByteView(), sender, receiver),
                 Status::Ok);
    CHECK(sender.valid());
    CHECK(receiver.valid());
    CHECK(!sender.encapsulated_key().empty());
    CHECK(!receiver.encapsulated_key().empty());
    CHECK_SIZE(kem.encap_count, 1);
    CHECK_SIZE(kem.decap_count, 1);

    const Bytes aad = text("gateway-aad");
    const Bytes plaintext = text("authenticated payload");
    Bytes ciphertext;
    CHECK_STATUS(sender.Seal(ByteView(aad), ByteView(plaintext), ciphertext),
                 Status::Ok);
    CHECK_SIZE(ciphertext.size(), plaintext.size() + 16);
    CHECK_SIZE(sender.sequence(), 1);
    CHECK_SIZE(aead.last_nonce.size(), 12);

    Bytes decrypted;
    CHECK_STATUS(receiver.Open(ByteView(aad), ByteView(ciphertext), decrypted),
                 Status::Ok);
    CHECK_BYTES(decrypted, plaintext);
    CHECK_SIZE(receiver.sequence(), 1);

    Bytes sender_export;
    Bytes receiver_export;
    CHECK_STATUS(sender.Export(ByteView(text("exporter-context")), 32,
                               sender_export),
                 Status::Ok);
    CHECK_STATUS(receiver.Export(ByteView(text("exporter-context")), 32,
                                 receiver_export),
                 Status::Ok);
    CHECK_SIZE(sender_export.size(), 32);
    CHECK_BYTES(sender_export, receiver_export);

    Bytes in_place = text("in-place payload");
    const Bytes in_place_plaintext = in_place;
    const Bytes in_place_aad = text("in-place-aad");
    CHECK_STATUS(sender.Seal(ByteView(in_place_aad), ByteView(in_place),
                             in_place),
                 Status::Ok);
    CHECK_STATUS(receiver.Open(ByteView(in_place_aad), ByteView(in_place),
                               in_place),
                 Status::Ok);
    CHECK_BYTES(in_place, in_place_plaintext);
}

void test_auth_psk_roundtrip_and_psk_binding() {
    const Suite suite{kKemX25519, kKdfHkdfSha384, kAeadChaCha20Poly1305};
    FakeKdf kdf{kKdfHkdfSha384};
    FakeAead aead{kAeadChaCha20Poly1305};
    FakeKem kem{kKemX25519};
    const Bytes info = text("gateway-psk-info");
    const Bytes psk(32, 0x11);
    const Bytes psk_id = text("gateway-psk-id");
    Context sender;
    Context receiver;

    CHECK_STATUS(setup_pair(kdf, &aead, kem, suite, Mode::AuthPsk,
                            ByteView(info), ByteView(psk), ByteView(psk_id),
                            sender, receiver),
                 Status::Ok);

    const Bytes aad = text("gateway-psk-aad");
    const Bytes plaintext = text("psk protected payload");
    Bytes ciphertext;
    CHECK_STATUS(sender.Seal(ByteView(aad), ByteView(plaintext), ciphertext),
                 Status::Ok);
    Bytes decrypted;
    CHECK_STATUS(receiver.Open(ByteView(aad), ByteView(ciphertext), decrypted),
                 Status::Ok);
    CHECK_BYTES(decrypted, plaintext);

    Bytes sender_export;
    Bytes receiver_export;
    CHECK_STATUS(sender.Export(ByteView(text("psk-exporter")), 64,
                               sender_export),
                 Status::Ok);
    CHECK_STATUS(receiver.Export(ByteView(text("psk-exporter")), 64,
                                 receiver_export),
                 Status::Ok);
    CHECK_BYTES(sender_export, receiver_export);

    Bytes wrong_psk = psk;
    wrong_psk[0] ^= 0xff;
    Context wrong_receiver;
    const Bytes receiver_private = text("receiver-private-key");
    const Bytes sender_public = text("sender-public-key");
    CHECK_STATUS(wrong_receiver.SetupReceiver(
                     suite, Mode::AuthPsk, kdf, &aead, kem,
                     ByteView(sender.encapsulated_key()),
                     ByteView(receiver_private), ByteView(sender_public),
                     ByteView(info), ByteView(wrong_psk), ByteView(psk_id)),
                 Status::Ok);

    Bytes wrong_plaintext;
    CHECK_STATUS(wrong_receiver.Open(ByteView(aad), ByteView(ciphertext),
                                     wrong_plaintext),
                 Status::CryptoFailure);
    CHECK_SIZE(wrong_receiver.sequence(), 0);
    Bytes wrong_export;
    CHECK_STATUS(wrong_receiver.Export(ByteView(text("psk-exporter")), 64,
                                       wrong_export),
                 Status::Ok);
    CHECK(wrong_export != sender_export);
}

void test_mode_and_psk_rejections() {
    const Suite suite{kKemP256, kKdfHkdfSha256, kAeadAes128Gcm};
    FakeKdf kdf{kKdfHkdfSha256};
    FakeAead aead{kAeadAes128Gcm};
    FakeKem kem{kKemP256};
    const Bytes receiver_public = text("receiver-public-key");
    const Bytes sender_private = text("sender-private-key");
    const Bytes receiver_private = text("receiver-private-key");
    const Bytes sender_public = text("sender-public-key");
    const Bytes info = text("info");
    const Bytes psk31(31, 0x11);
    const Bytes psk32(32, 0x22);
    const Bytes psk_id = text("psk-id");
    const Bytes encapsulated = text("encapsulated");

    Context sender;
    CHECK_STATUS(sender.SetupSender(
                     suite, Mode::Base, kdf, &aead, kem,
                     ByteView(receiver_public), ByteView(sender_private),
                     ByteView(info), ByteView(), ByteView()),
                 Status::UnsupportedMode);
    CHECK_STATUS(sender.SetupSender(
                     suite, Mode::Psk, kdf, &aead, kem,
                     ByteView(receiver_public), ByteView(sender_private),
                     ByteView(info), ByteView(psk32), ByteView(psk_id)),
                 Status::UnsupportedMode);

    Context receiver;
    CHECK_STATUS(receiver.SetupReceiver(
                     suite, Mode::Base, kdf, &aead, kem,
                     ByteView(encapsulated), ByteView(receiver_private),
                     ByteView(sender_public), ByteView(info), ByteView(),
                     ByteView()),
                 Status::UnsupportedMode);
    CHECK_STATUS(receiver.SetupReceiver(
                     suite, Mode::Psk, kdf, &aead, kem,
                     ByteView(encapsulated), ByteView(receiver_private),
                     ByteView(sender_public), ByteView(info), ByteView(psk32),
                     ByteView(psk_id)),
                 Status::UnsupportedMode);
    CHECK_SIZE(kem.encap_count, 0);
    CHECK_SIZE(kem.decap_count, 0);

    CHECK_STATUS(sender.SetupSender(
                     suite, Mode::AuthPsk, kdf, &aead, kem,
                     ByteView(receiver_public), ByteView(sender_private),
                     ByteView(info), ByteView(psk31), ByteView(psk_id)),
                 Status::InvalidPsk);
    CHECK_STATUS(sender.SetupSender(
                     suite, Mode::AuthPsk, kdf, &aead, kem,
                     ByteView(receiver_public), ByteView(sender_private),
                     ByteView(info), ByteView(psk32), ByteView()),
                 Status::InvalidPsk);
    CHECK_STATUS(sender.SetupSender(
                     suite, Mode::Auth, kdf, &aead, kem,
                     ByteView(receiver_public), ByteView(sender_private),
                     ByteView(info), ByteView(psk32), ByteView()),
                 Status::InvalidPsk);
    CHECK_STATUS(sender.SetupSender(
                     suite, Mode::Auth, kdf, &aead, kem,
                     ByteView(receiver_public), ByteView(sender_private),
                     ByteView(info), ByteView(), ByteView(psk_id)),
                 Status::InvalidPsk);
    CHECK_SIZE(kem.encap_count, 0);

    CHECK_STATUS(sender.SetupSender(
                     suite, Mode::Auth, kdf, &aead, kem, ByteView(),
                     ByteView(sender_private), ByteView(info), ByteView(),
                     ByteView()),
                 Status::InvalidArgument);
    CHECK_STATUS(sender.SetupSender(
                     suite, Mode::Auth, kdf, &aead, kem,
                     ByteView(receiver_public), ByteView(), ByteView(info),
                     ByteView(), ByteView()),
                 Status::InvalidArgument);
    CHECK_STATUS(receiver.SetupReceiver(
                     suite, Mode::Auth, kdf, &aead, kem, ByteView(),
                     ByteView(receiver_private), ByteView(sender_public),
                     ByteView(info), ByteView(), ByteView()),
                 Status::InvalidArgument);
    CHECK_STATUS(receiver.SetupReceiver(
                     suite, Mode::Auth, kdf, &aead, kem,
                     ByteView(encapsulated), ByteView(),
                     ByteView(sender_public), ByteView(info), ByteView(),
                     ByteView()),
                 Status::InvalidArgument);
    CHECK_STATUS(receiver.SetupReceiver(
                     suite, Mode::Auth, kdf, &aead, kem,
                     ByteView(encapsulated), ByteView(receiver_private),
                     ByteView(), ByteView(info), ByteView(), ByteView()),
                 Status::InvalidArgument);
    CHECK_SIZE(kem.encap_count, 0);
    CHECK_SIZE(kem.decap_count, 0);
}

void test_info_aad_and_ciphertext_tamper() {
    const Suite suite{kKemP256, kKdfHkdfSha256, kAeadAes128Gcm};
    FakeKdf kdf{kKdfHkdfSha256};
    FakeAead aead{kAeadAes128Gcm};
    FakeKem kem{kKemP256};
    const Bytes receiver_public = text("receiver-public-key");
    const Bytes sender_private = text("sender-private-key");
    const Bytes receiver_private = text("receiver-private-key");
    const Bytes sender_public = text("sender-public-key");
    const Bytes sender_info = text("sender-info");
    const Bytes receiver_info = text("receiver-info");

    Context sender;
    CHECK_STATUS(sender.SetupSender(
                     suite, Mode::Auth, kdf, &aead, kem,
                     ByteView(receiver_public), ByteView(sender_private),
                     ByteView(sender_info), ByteView(), ByteView()),
                 Status::Ok);

    Context wrong_info_receiver;
    CHECK_STATUS(wrong_info_receiver.SetupReceiver(
                     suite, Mode::Auth, kdf, &aead, kem,
                     ByteView(sender.encapsulated_key()),
                     ByteView(receiver_private), ByteView(sender_public),
                     ByteView(receiver_info), ByteView(), ByteView()),
                 Status::Ok);

    Context receiver;
    CHECK_STATUS(receiver.SetupReceiver(
                     suite, Mode::Auth, kdf, &aead, kem,
                     ByteView(sender.encapsulated_key()),
                     ByteView(receiver_private), ByteView(sender_public),
                     ByteView(sender_info), ByteView(), ByteView()),
                 Status::Ok);

    const Bytes aad = text("aad-one");
    const Bytes plaintext = text("first message");
    Bytes ciphertext;
    CHECK_STATUS(sender.Seal(ByteView(aad), ByteView(plaintext), ciphertext),
                 Status::Ok);

    Bytes plaintext_out;
    CHECK_STATUS(wrong_info_receiver.Open(ByteView(aad), ByteView(ciphertext),
                                          plaintext_out),
                 Status::CryptoFailure);
    CHECK_SIZE(wrong_info_receiver.sequence(), 0);

    CHECK_STATUS(receiver.Open(ByteView(aad), ByteView(ciphertext),
                               plaintext_out),
                 Status::Ok);
    CHECK_BYTES(plaintext_out, plaintext);
    CHECK_SIZE(receiver.sequence(), 1);

    const Bytes aad_two = text("aad-two");
    const Bytes plaintext_two = text("second message");
    Bytes ciphertext_two;
    CHECK_STATUS(sender.Seal(ByteView(aad_two), ByteView(plaintext_two),
                             ciphertext_two),
                 Status::Ok);

    const Bytes wrong_aad = text("wrong-aad");
    CHECK_STATUS(receiver.Open(ByteView(wrong_aad), ByteView(ciphertext_two),
                               plaintext_out),
                 Status::CryptoFailure);
    CHECK_SIZE(receiver.sequence(), 1);
    CHECK_STATUS(receiver.Open(ByteView(aad_two), ByteView(ciphertext_two),
                               plaintext_out),
                 Status::Ok);
    CHECK_BYTES(plaintext_out, plaintext_two);
    CHECK_SIZE(receiver.sequence(), 2);

    const Bytes plaintext_three = text("third message");
    Bytes ciphertext_three;
    CHECK_STATUS(sender.Seal(ByteView(aad_two), ByteView(plaintext_three),
                             ciphertext_three),
                 Status::Ok);
    Bytes tampered = ciphertext_three;
    tampered[0] ^= 0x80;
    CHECK_STATUS(receiver.Open(ByteView(aad_two), ByteView(tampered),
                               plaintext_out),
                 Status::CryptoFailure);
    CHECK_SIZE(receiver.sequence(), 2);
    CHECK_STATUS(receiver.Open(ByteView(aad_two), ByteView(ciphertext_three),
                               plaintext_out),
                 Status::Ok);
    CHECK_BYTES(plaintext_out, plaintext_three);
    CHECK_SIZE(receiver.sequence(), 3);
}

void test_aead_failure_does_not_advance() {
    const Suite suite{kKemP256, kKdfHkdfSha256, kAeadAes128Gcm};
    FakeKdf kdf{kKdfHkdfSha256};
    FakeAead aead{kAeadAes128Gcm};
    FakeKem kem{kKemP256};
    const Bytes info = text("info");
    Context sender;
    Context receiver;

    CHECK_STATUS(setup_pair(kdf, &aead, kem, suite, Mode::Auth, ByteView(info),
                            ByteView(), ByteView(), sender, receiver),
                 Status::Ok);

    const Bytes aad = text("aad");
    const Bytes plaintext = text("payload");
    Bytes ciphertext;

    aead.fail_seal = true;
    CHECK_STATUS(sender.Seal(ByteView(aad), ByteView(plaintext), ciphertext),
                 Status::CryptoFailure);
    CHECK_SIZE(sender.sequence(), 0);
    CHECK(!sender.locked());

    aead.fail_seal = false;
    CHECK_STATUS(sender.Seal(ByteView(aad), ByteView(plaintext), ciphertext),
                 Status::Ok);
    CHECK_SIZE(sender.sequence(), 1);

    aead.fail_open = true;
    Bytes plaintext_out;
    CHECK_STATUS(receiver.Open(ByteView(aad), ByteView(ciphertext),
                               plaintext_out),
                 Status::CryptoFailure);
    CHECK_SIZE(receiver.sequence(), 0);
    CHECK(!receiver.locked());

    aead.fail_open = false;
    CHECK_STATUS(receiver.Open(ByteView(aad), ByteView(ciphertext),
                               plaintext_out),
                 Status::Ok);
    CHECK_BYTES(plaintext_out, plaintext);
    CHECK_SIZE(receiver.sequence(), 1);
}

void test_sequence_limit_locks_permanently() {
    const Suite suite{kKemP256, kKdfHkdfSha256, kAeadAes128Gcm};
    FakeKdf kdf{kKdfHkdfSha256};
    FakeAead aead{kAeadAes128Gcm};
    FakeKem kem{kKemP256};
    const Bytes info = text("limit-info");
    const Bytes aad = text("limit-aad");
    const Bytes plaintext = text("limit-message");
    ContextOptions options;
    options.max_seq = 1;

    Context sender;
    Context receiver;
    CHECK_STATUS(setup_pair(kdf, &aead, kem, suite, Mode::Auth, ByteView(info),
                            ByteView(), ByteView(), sender, receiver, options),
                 Status::Ok);

    Bytes ciphertext;
    CHECK_STATUS(sender.Seal(ByteView(aad), ByteView(plaintext), ciphertext),
                 Status::Ok);
    CHECK_SIZE(sender.sequence(), 1);
    CHECK(sender.locked());
    CHECK_STATUS(sender.Seal(ByteView(aad), ByteView(plaintext), ciphertext),
                 Status::MessageLimitReached);
    CHECK_SIZE(sender.sequence(), 1);
    CHECK(sender.locked());

    Bytes tampered;
    CHECK_STATUS(sender.Seal(ByteView(aad), ByteView(plaintext), tampered),
                 Status::MessageLimitReached);
    CHECK_SIZE(tampered.size(), 0);

    Bytes plaintext_out;
    // A failed Open must not consume the single allowed sequence value.
    CHECK_STATUS(receiver.Open(ByteView(text("wrong-aad")),
                               ByteView(sender.encapsulated_key()),
                               plaintext_out),
                 Status::CryptoFailure);
    CHECK_SIZE(receiver.sequence(), 0);

    // Recreate a valid ciphertext context with a fresh sender because the
    // previous sender above is intentionally locked.
    Context sender_two;
    Context receiver_two;
    CHECK_STATUS(setup_pair(kdf, &aead, kem, suite, Mode::Auth, ByteView(info),
                            ByteView(), ByteView(), sender_two, receiver_two,
                            options),
                 Status::Ok);
    Bytes ciphertext_two;
    CHECK_STATUS(sender_two.Seal(ByteView(aad), ByteView(plaintext),
                                 ciphertext_two),
                 Status::Ok);
    CHECK_STATUS(receiver_two.Open(ByteView(text("wrong-aad")),
                                   ByteView(ciphertext_two), plaintext_out),
                 Status::CryptoFailure);
    CHECK_SIZE(receiver_two.sequence(), 0);
    CHECK_STATUS(receiver_two.Open(ByteView(aad), ByteView(ciphertext_two),
                                   plaintext_out),
                 Status::Ok);
    CHECK_SIZE(receiver_two.sequence(), 1);
    CHECK(receiver_two.locked());
    CHECK_STATUS(receiver_two.Open(ByteView(aad), ByteView(ciphertext_two),
                                   plaintext_out),
                 Status::MessageLimitReached);
}

void test_export_only_and_export_bounds() {
    const Suite export_suite{kKemP256, kKdfHkdfSha256, kAeadExportOnly};
    FakeKdf kdf{kKdfHkdfSha256};
    FakeKem kem{kKemP256};
    const Bytes info = text("export-only-info");
    Context sender;
    Context receiver;

    CHECK_STATUS(setup_pair(kdf, nullptr, kem, export_suite, Mode::Auth,
                            ByteView(info), ByteView(), ByteView(), sender,
                            receiver),
                 Status::Ok);
    CHECK(sender.valid());
    CHECK(receiver.valid());
    CHECK_SIZE(sender.max_seq(), 0);
    CHECK_SIZE(sender.sequence(), 0);

    Bytes ciphertext;
    CHECK_STATUS(sender.Seal(ByteView(text("aad")), ByteView(text("payload")),
                             ciphertext),
                 Status::ExportOnly);
    CHECK_SIZE(sender.sequence(), 0);
    CHECK(!sender.locked());

    Bytes plaintext;
    CHECK_STATUS(receiver.Open(ByteView(text("aad")),
                               ByteView(text("ciphertext")), plaintext),
                 Status::ExportOnly);

    Bytes sender_export;
    Bytes receiver_export;
    CHECK_STATUS(sender.Export(ByteView(text("export-context")), 32,
                               sender_export),
                 Status::Ok);
    CHECK_STATUS(receiver.Export(ByteView(text("export-context")), 32,
                                 receiver_export),
                 Status::Ok);
    CHECK_BYTES(sender_export, receiver_export);

    Bytes maximum_export;
    CHECK_STATUS(sender.Export(ByteView(text("long-export")), 255U * 32U,
                               maximum_export),
                 Status::Ok);
    CHECK_SIZE(maximum_export.size(), 255U * 32U);
    CHECK_STATUS(sender.Export(ByteView(text("long-export")),
                               255U * 32U + 1U, maximum_export),
                 Status::InvalidLength);
    CHECK_SIZE(maximum_export.size(), 0);
}

void test_callback_contract_mismatches() {
    const Suite suite{kKemP256, kKdfHkdfSha256, kAeadAes128Gcm};
    const Bytes receiver_public = text("receiver-public-key");
    const Bytes sender_private = text("sender-private-key");
    const Bytes info = text("info");
    Context sender;

    FakeKdf wrong_kdf_id{kKdfHkdfSha384};
    FakeAead good_aead{kAeadAes128Gcm};
    FakeKem good_kem{kKemP256};
    CHECK_STATUS(sender.SetupSender(
                     suite, Mode::Auth, wrong_kdf_id, &good_aead, good_kem,
                     ByteView(receiver_public), ByteView(sender_private),
                     ByteView(info), ByteView(), ByteView()),
                 Status::CallbackMismatch);

    FakeKdf wrong_kdf_length{kKdfHkdfSha256, 16};
    CHECK_STATUS(sender.SetupSender(
                     suite, Mode::Auth, wrong_kdf_length, &good_aead, good_kem,
                     ByteView(receiver_public), ByteView(sender_private),
                     ByteView(info), ByteView(), ByteView()),
                 Status::InvalidCallback);

    FakeKdf good_kdf{kKdfHkdfSha256};
    FakeAead wrong_aead_id{kAeadAes256Gcm};
    CHECK_STATUS(sender.SetupSender(
                     suite, Mode::Auth, good_kdf, &wrong_aead_id, good_kem,
                     ByteView(receiver_public), ByteView(sender_private),
                     ByteView(info), ByteView(), ByteView()),
                 Status::CallbackMismatch);

    FakeAead wrong_aead_length{kAeadAes128Gcm, 16, 12, 8};
    CHECK_STATUS(sender.SetupSender(
                     suite, Mode::Auth, good_kdf, &wrong_aead_length, good_kem,
                     ByteView(receiver_public), ByteView(sender_private),
                     ByteView(info), ByteView(), ByteView()),
                 Status::InvalidCallback);

    FakeAead good_aead_two{kAeadAes128Gcm};
    FakeKem wrong_kem_id{kKemX25519};
    CHECK_STATUS(sender.SetupSender(
                     suite, Mode::Auth, good_kdf, &good_aead_two, wrong_kem_id,
                     ByteView(receiver_public), ByteView(sender_private),
                     ByteView(info), ByteView(), ByteView()),
                 Status::CallbackMismatch);

    FakeKem wrong_kem_length{kKemP256, 0, 32};
    CHECK_STATUS(sender.SetupSender(
                     suite, Mode::Auth, good_kdf, &good_aead_two,
                     wrong_kem_length, ByteView(receiver_public),
                     ByteView(sender_private), ByteView(info), ByteView(),
                     ByteView()),
                 Status::InvalidCallback);

    CHECK_STATUS(sender.SetupSender(
                     suite, Mode::Auth, good_kdf, nullptr, good_kem,
                     ByteView(receiver_public), ByteView(sender_private),
                     ByteView(info), ByteView(), ByteView()),
                 Status::InvalidArgument);

    const Suite export_suite{kKemP256, kKdfHkdfSha256, kAeadExportOnly};
    FakeAead non_export_aead{kAeadAes128Gcm};
    CHECK_STATUS(sender.SetupSender(
                     export_suite, Mode::Auth, good_kdf, &non_export_aead,
                     good_kem, ByteView(receiver_public),
                     ByteView(sender_private), ByteView(info), ByteView(),
                     ByteView()),
                 Status::CallbackMismatch);
}

void test_nonce_derivation() {
    const Bytes base = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05,
                        0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b};
    Bytes nonce;
    CHECK_STATUS(derive_nonce(ByteView(base), 0, nonce), Status::Ok);
    CHECK_BYTES(nonce, base);

    CHECK_STATUS(derive_nonce(ByteView(base), 1, nonce), Status::Ok);
    Bytes expected = base;
    expected[11] ^= 0x01;
    CHECK_BYTES(nonce, expected);

    CHECK_STATUS(derive_nonce(ByteView(base), 0x0102, nonce), Status::Ok);
    expected = base;
    expected[10] ^= 0x01;
    expected[11] ^= 0x02;
    CHECK_BYTES(nonce, expected);

    const Bytes one_byte = {0x7f};
    CHECK_STATUS(derive_nonce(ByteView(one_byte), 255, nonce), Status::Ok);
    CHECK_BYTES(nonce, Bytes(1, 0x80));
    CHECK_STATUS(derive_nonce(ByteView(one_byte), 256, nonce),
                 Status::InvalidLength);

    const Bytes empty;
    CHECK_STATUS(derive_nonce(ByteView(empty), 0, nonce), Status::Ok);
    CHECK_SIZE(nonce.size(), 0);
}

}  // namespace

int main() {
    test_suite_whitelist_and_ids();
    test_labeled_kdf_domain_separation();
    test_auth_roundtrip_and_export();
    test_auth_psk_roundtrip_and_psk_binding();
    test_mode_and_psk_rejections();
    test_info_aad_and_ciphertext_tamper();
    test_aead_failure_does_not_advance();
    test_sequence_limit_locks_permanently();
    test_export_only_and_export_bounds();
    test_callback_contract_mismatches();
    test_nonce_derivation();

    if (g_failures == 0) {
        std::printf("hpke_tests: %d checks passed\n", g_checks);
        return 0;
    }
    std::fprintf(stderr, "hpke_tests: %d/%d checks failed\n", g_failures,
                 g_checks);
    return 1;
}
