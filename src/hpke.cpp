#include "hpke/hpke.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace hpke {
namespace {

void secure_zero(void* data, std::size_t size) noexcept {
    volatile std::uint8_t* bytes =
        static_cast<volatile std::uint8_t*>(data);
    while (size != 0) {
        *bytes++ = 0;
        --size;
    }
}

void secure_zero(Bytes& bytes) noexcept {
    if (!bytes.empty()) {
        secure_zero(bytes.data(), bytes.size());
    }
    bytes.clear();
}

void append(Bytes& target, ByteView source) {
    if (source.empty()) {
        return;
    }
    target.insert(target.end(), source.data(), source.data() + source.size());
}

void append(Bytes& target, const char* text, std::size_t size) {
    target.insert(target.end(), text, text + size);
}

void append_u16(Bytes& target, std::uint16_t value) {
    target.push_back(static_cast<std::uint8_t>(value >> 8));
    target.push_back(static_cast<std::uint8_t>(value & 0xff));
}

std::size_t expected_hash_length(std::uint16_t kdf_id) noexcept {
    switch (kdf_id) {
        case kKdfHkdfSha256:
            return 32;
        case kKdfHkdfSha384:
            return 64;
        default:
            return 0;
    }
}

Status validate_kdf(const Suite& suite, Kdf& kdf) noexcept {
    if (kdf.kdf_id() != suite.kdf_id) {
        return Status::CallbackMismatch;
    }
    const std::size_t expected = expected_hash_length(suite.kdf_id);
    if (expected == 0 || kdf.hash_length() != expected) {
        return Status::InvalidCallback;
    }
    return Status::Ok;
}

Status validate_aead(const Suite& suite, Aead* aead) noexcept {
    const std::size_t expected_key = key_length_for_aead(suite.aead_id);
    const std::size_t expected_nonce = nonce_length_for_aead(suite.aead_id);
    const std::size_t expected_tag = tag_length_for_aead(suite.aead_id);

    if (suite.aead_id == kAeadExportOnly) {
        if (aead == nullptr) {
            return Status::Ok;
        }
        if (aead->aead_id() != suite.aead_id) {
            return Status::CallbackMismatch;
        }
        if (aead->key_length() != expected_key ||
            aead->nonce_length() != expected_nonce ||
            aead->tag_length() != expected_tag) {
            return Status::InvalidCallback;
        }
        return Status::Ok;
    }

    if (aead == nullptr) {
        return Status::InvalidArgument;
    }
    if (aead->aead_id() != suite.aead_id) {
        return Status::CallbackMismatch;
    }
    if (aead->key_length() != expected_key ||
        aead->nonce_length() != expected_nonce ||
        aead->tag_length() != expected_tag) {
        return Status::InvalidCallback;
    }
    return Status::Ok;
}

Status validate_kem(const Suite& suite, Kem& kem) noexcept {
    if (kem.kem_id() != suite.kem_id) {
        return Status::CallbackMismatch;
    }
    if (kem.encapsulated_key_length() == 0 ||
        kem.shared_secret_length() == 0) {
        return Status::InvalidCallback;
    }
    return Status::Ok;
}

Status validate_psk(Mode mode, ByteView psk, ByteView psk_id) noexcept {
    if (mode == Mode::AuthPsk) {
        if (psk.size() < 32 || psk_id.empty()) {
            return Status::InvalidPsk;
        }
        return Status::Ok;
    }
    if (mode == Mode::Auth) {
        if (!psk.empty() || !psk_id.empty()) {
            return Status::InvalidPsk;
        }
        return Status::Ok;
    }
    return Status::UnsupportedMode;
}

std::uint64_t nonce_capacity(std::size_t nonce_length) noexcept {
    if (nonce_length >= 8) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    if (nonce_length == 0) {
        return 0;
    }
    return std::uint64_t{1} << (8U * static_cast<unsigned>(nonce_length));
}

Status choose_max_seq(const ContextOptions& options, std::size_t nonce_length,
                      std::uint64_t& max_seq) noexcept {
    if (nonce_length == 0) {
        max_seq = 0;
        return Status::Ok;
    }

    const std::uint64_t capacity = nonce_capacity(nonce_length);
    if (options.max_seq == 0) {
        max_seq = capacity;
        return Status::Ok;
    }
    if (options.max_seq > capacity) {
        return Status::InvalidLength;
    }
    max_seq = options.max_seq;
    return Status::Ok;
}

Status fail_and_clear(Status status, Bytes& out) noexcept {
    out.clear();
    return status;
}

Status validate_setup(const Suite& suite, Mode mode, Kdf& kdf, Aead* aead,
                      Kem& kem, ByteView psk, ByteView psk_id,
                      const ContextOptions& options, std::uint64_t& max_seq,
                      std::size_t& nonce_length, std::size_t& tag_length) {
    Status status = validate_suite(suite);
    if (status != Status::Ok) {
        return status;
    }
    if (mode != Mode::Auth && mode != Mode::AuthPsk) {
        return Status::UnsupportedMode;
    }

    status = validate_kdf(suite, kdf);
    if (status != Status::Ok) {
        return status;
    }
    status = validate_aead(suite, aead);
    if (status != Status::Ok) {
        return status;
    }
    status = validate_psk(mode, psk, psk_id);
    if (status != Status::Ok) {
        return status;
    }
    status = validate_kem(suite, kem);
    if (status != Status::Ok) {
        return status;
    }

    nonce_length = nonce_length_for_aead(suite.aead_id);
    tag_length = tag_length_for_aead(suite.aead_id);
    return choose_max_seq(options, nonce_length, max_seq);
}

}  // namespace

const char* status_message(Status status) noexcept {
    switch (status) {
        case Status::Ok:
            return "ok";
        case Status::InvalidSuite:
            return "invalid or unsupported suite";
        case Status::UnsupportedMode:
            return "unsupported HPKE mode; sender authentication is required";
        case Status::InvalidPsk:
            return "invalid PSK/PSK-id for the selected mode";
        case Status::InvalidArgument:
            return "invalid argument";
        case Status::InvalidLength:
            return "invalid length";
        case Status::InvalidContext:
            return "invalid HPKE context";
        case Status::CallbackMismatch:
            return "crypto callback algorithm mismatch";
        case Status::InvalidCallback:
            return "crypto callback contract violation";
        case Status::CryptoFailure:
            return "cryptographic operation failed";
        case Status::ExportOnly:
            return "AEAD is export-only";
        case Status::MessageLimitReached:
            return "message limit reached; context permanently locked";
        default:
            return "unknown status";
    }
}

Status validate_suite(const Suite& suite) noexcept {
    switch (suite.kem_id) {
        case kKemP256:
        case kKemX25519:
            break;
        default:
            return Status::InvalidSuite;
    }

    switch (suite.kdf_id) {
        case kKdfHkdfSha256:
        case kKdfHkdfSha384:
            break;
        default:
            return Status::InvalidSuite;
    }

    switch (suite.aead_id) {
        case kAeadAes128Gcm:
        case kAeadAes256Gcm:
        case kAeadChaCha20Poly1305:
        case kAeadExportOnly:
            break;
        default:
            return Status::InvalidSuite;
    }
    return Status::Ok;
}

bool is_export_only(const Suite& suite) noexcept {
    return suite.aead_id == kAeadExportOnly;
}

std::size_t key_length_for_aead(std::uint16_t aead_id) noexcept {
    switch (aead_id) {
        case kAeadAes128Gcm:
            return 16;
        case kAeadAes256Gcm:
        case kAeadChaCha20Poly1305:
            return 32;
        case kAeadExportOnly:
            return 0;
        default:
            return 0;
    }
}

std::size_t nonce_length_for_aead(std::uint16_t aead_id) noexcept {
    switch (aead_id) {
        case kAeadAes128Gcm:
        case kAeadAes256Gcm:
        case kAeadChaCha20Poly1305:
            return 12;
        case kAeadExportOnly:
            return 0;
        default:
            return 0;
    }
}

std::size_t tag_length_for_aead(std::uint16_t aead_id) noexcept {
    switch (aead_id) {
        case kAeadAes128Gcm:
        case kAeadAes256Gcm:
        case kAeadChaCha20Poly1305:
            return 16;
        case kAeadExportOnly:
            return 0;
        default:
            return 0;
    }
}

Status build_suite_id(const Suite& suite, Bytes& suite_id) {
    suite_id.clear();
    const Status status = validate_suite(suite);
    if (status != Status::Ok) {
        return status;
    }

    Bytes result;
    result.reserve(10);
    append(result, "HPKE", 4);
    append_u16(result, suite.kem_id);
    append_u16(result, suite.kdf_id);
    append_u16(result, suite.aead_id);
    suite_id.swap(result);
    return Status::Ok;
}

Status LabeledExtract(const Suite& suite, Kdf& kdf, ByteView salt,
                      ByteView label, ByteView ikm, Bytes& out) {
    Status status = validate_suite(suite);
    if (status != Status::Ok) {
        return fail_and_clear(status, out);
    }
    status = validate_kdf(suite, kdf);
    if (status != Status::Ok) {
        return fail_and_clear(status, out);
    }

    Bytes suite_id;
    status = build_suite_id(suite, suite_id);
    if (status != Status::Ok) {
        return fail_and_clear(status, out);
    }

    Bytes labeled_ikm;
    labeled_ikm.reserve(7 + suite_id.size() + label.size() + ikm.size());
    append(labeled_ikm, "HPKE-v1", 7);
    append(labeled_ikm, ByteView(suite_id));
    append(labeled_ikm, label);
    append(labeled_ikm, ikm);

    Bytes result(kdf.hash_length());
    const bool ok =
        kdf.extract(salt, ByteView(labeled_ikm), MutableByteView(result));
    secure_zero(labeled_ikm);
    if (!ok) {
        secure_zero(result);
        out.clear();
        return Status::CryptoFailure;
    }
    out.swap(result);
    return Status::Ok;
}

Status LabeledExpand(const Suite& suite, Kdf& kdf, ByteView prk,
                     ByteView label, ByteView info, std::size_t length,
                     Bytes& out) {
    Status status = validate_suite(suite);
    if (status != Status::Ok) {
        return fail_and_clear(status, out);
    }
    status = validate_kdf(suite, kdf);
    if (status != Status::Ok) {
        return fail_and_clear(status, out);
    }
    if (prk.size() != kdf.hash_length()) {
        return fail_and_clear(Status::InvalidLength, out);
    }

    const std::size_t maximum = 255U * kdf.hash_length();
    if (length > maximum || length > 0xffffU) {
        return fail_and_clear(Status::InvalidLength, out);
    }
    if (length == 0) {
        out.clear();
        return Status::Ok;
    }

    Bytes suite_id;
    status = build_suite_id(suite, suite_id);
    if (status != Status::Ok) {
        return fail_and_clear(status, out);
    }

    Bytes labeled_info;
    labeled_info.reserve(7 + suite_id.size() + label.size() + 2 + info.size());
    append(labeled_info, "HPKE-v1", 7);
    append(labeled_info, ByteView(suite_id));
    append(labeled_info, label);
    append_u16(labeled_info, static_cast<std::uint16_t>(length));
    append(labeled_info, info);

    Bytes result(length);
    const bool ok = kdf.expand(prk, ByteView(labeled_info), length,
                               MutableByteView(result));
    secure_zero(labeled_info);
    if (!ok) {
        secure_zero(result);
        out.clear();
        return Status::CryptoFailure;
    }
    out.swap(result);
    return Status::Ok;
}

Status derive_nonce(ByteView base_nonce, std::uint64_t sequence,
                    Bytes& nonce) {
    const std::size_t length = base_nonce.size();
    if (length == 0) {
        if (sequence != 0) {
            nonce.clear();
            return Status::InvalidLength;
        }
        nonce.clear();
        return Status::Ok;
    }
    if (length < 8) {
        const std::uint64_t capacity = nonce_capacity(length);
        if (sequence >= capacity) {
            nonce.clear();
            return Status::InvalidLength;
        }
    }

    Bytes result;
    if (!base_nonce.empty()) {
        result.assign(base_nonce.data(), base_nonce.data() + base_nonce.size());
    }
    const std::size_t xor_bytes = std::min<std::size_t>(length, 8);
    for (std::size_t i = 0; i < xor_bytes; ++i) {
        const std::uint8_t sequence_byte =
            static_cast<std::uint8_t>(sequence >> (8U * i));
        result[length - 1U - i] ^= sequence_byte;
    }
    nonce.swap(result);
    return Status::Ok;
}

Status derive_key_schedule(const Suite& suite, Mode mode, Kdf& kdf,
                           ByteView shared_secret, ByteView info, ByteView psk,
                           ByteView psk_id, KeyScheduleResult& out) {
    secure_zero(out.key);
    secure_zero(out.base_nonce);
    secure_zero(out.exporter_secret);
    out = KeyScheduleResult();
    Status status = validate_suite(suite);
    if (status != Status::Ok) {
        return status;
    }
    status = validate_kdf(suite, kdf);
    if (status != Status::Ok) {
        return status;
    }
    status = validate_psk(mode, psk, psk_id);
    if (status != Status::Ok) {
        return status;
    }
    if (shared_secret.empty()) {
        return Status::InvalidArgument;
    }

    const std::size_t expected_key = key_length_for_aead(suite.aead_id);
    const std::size_t expected_nonce = nonce_length_for_aead(suite.aead_id);

    KeyScheduleResult result;
    Bytes psk_id_hash;
    Bytes info_hash;

    status = LabeledExtract(suite, kdf, ByteView(), ByteView("psk_id_hash", 11),
                            psk_id, psk_id_hash);
    if (status != Status::Ok) {
        return status;
    }
    status = LabeledExtract(suite, kdf, ByteView(), ByteView("info_hash", 9),
                            info, info_hash);
    if (status != Status::Ok) {
        secure_zero(psk_id_hash);
        return status;
    }

    Bytes key_schedule_context;
    key_schedule_context.reserve(1 + psk_id_hash.size() + info_hash.size());
    key_schedule_context.push_back(static_cast<std::uint8_t>(mode));
    append(key_schedule_context, ByteView(psk_id_hash));
    append(key_schedule_context, ByteView(info_hash));

    Bytes secret;
    status = LabeledExtract(suite, kdf, shared_secret, ByteView("secret", 6),
                            psk, secret);
    secure_zero(psk_id_hash);
    secure_zero(info_hash);
    if (status != Status::Ok) {
        secure_zero(key_schedule_context);
        return status;
    }

    status = LabeledExpand(suite, kdf, ByteView(secret), ByteView("key", 3),
                           ByteView(key_schedule_context), expected_key,
                           result.key);
    if (status == Status::Ok) {
        status = LabeledExpand(
            suite, kdf, ByteView(secret), ByteView("base_nonce", 10),
            ByteView(key_schedule_context), expected_nonce, result.base_nonce);
    }
    if (status == Status::Ok) {
        status = LabeledExpand(suite, kdf, ByteView(secret), ByteView("exp", 3),
                               ByteView(key_schedule_context),
                               kdf.hash_length(), result.exporter_secret);
    }

    secure_zero(secret);
    secure_zero(key_schedule_context);
    if (status != Status::Ok) {
        secure_zero(result.key);
        secure_zero(result.base_nonce);
        secure_zero(result.exporter_secret);
        out = KeyScheduleResult();
        return status;
    }
    out = std::move(result);
    return Status::Ok;
}

Context::~Context() noexcept {
    reset();
}

Context::Context(Context&& other) noexcept {
    steal(other);
}

Context& Context::operator=(Context&& other) noexcept {
    if (this != &other) {
        reset();
        steal(other);
    }
    return *this;
}

void Context::reset() noexcept {
    secure_zero(key_);
    secure_zero(base_nonce_);
    secure_zero(exporter_secret_);
    encapsulated_key_.clear();
    suite_ = Suite{};
    mode_ = Mode::Base;
    kdf_ = nullptr;
    aead_ = nullptr;
    kem_ = nullptr;
    nonce_length_ = 0;
    tag_length_ = 0;
    sequence_ = 0;
    max_seq_ = 0;
    valid_ = false;
    locked_ = false;
}

void Context::steal(Context& other) noexcept {
    suite_ = other.suite_;
    mode_ = other.mode_;
    kdf_ = other.kdf_;
    aead_ = other.aead_;
    kem_ = other.kem_;
    key_ = std::move(other.key_);
    base_nonce_ = std::move(other.base_nonce_);
    exporter_secret_ = std::move(other.exporter_secret_);
    encapsulated_key_ = std::move(other.encapsulated_key_);
    nonce_length_ = other.nonce_length_;
    tag_length_ = other.tag_length_;
    sequence_ = other.sequence_;
    max_seq_ = other.max_seq_;
    valid_ = other.valid_;
    locked_ = other.locked_;
    other.reset();
}

void Context::advance_sequence() noexcept {
    if (max_seq_ == 0 || sequence_ + 1 >= max_seq_) {
        sequence_ = max_seq_;
        locked_ = true;
        return;
    }
    ++sequence_;
}

Status Context::SetupSender(const Suite& suite, Mode mode, Kdf& kdf,
                            Aead* aead, Kem& kem, ByteView recipient_public_key,
                            ByteView sender_private_key, ByteView info,
                            ByteView psk, ByteView psk_id,
                            const ContextOptions& options) {
    reset();

    std::uint64_t configured_max_seq = 0;
    std::size_t nonce_length = 0;
    std::size_t tag_length = 0;
    Status status =
        validate_setup(suite, mode, kdf, aead, kem, psk, psk_id, options,
                       configured_max_seq, nonce_length, tag_length);
    if (status != Status::Ok) {
        return status;
    }
    if (recipient_public_key.empty() || sender_private_key.empty()) {
        return Status::InvalidArgument;
    }

    Bytes encapsulated_key(kem.encapsulated_key_length());
    Bytes shared_secret(kem.shared_secret_length());
    if (!kem.auth_encap(recipient_public_key, sender_private_key,
                        MutableByteView(encapsulated_key),
                        MutableByteView(shared_secret))) {
        secure_zero(shared_secret);
        return Status::CryptoFailure;
    }

    KeyScheduleResult schedule;
    status = derive_key_schedule(suite, mode, kdf, ByteView(shared_secret),
                                 info, psk, psk_id, schedule);
    secure_zero(shared_secret);
    if (status != Status::Ok) {
        secure_zero(encapsulated_key);
        return status;
    }

    suite_ = suite;
    mode_ = mode;
    kdf_ = &kdf;
    aead_ = aead;
    kem_ = &kem;
    key_ = std::move(schedule.key);
    base_nonce_ = std::move(schedule.base_nonce);
    exporter_secret_ = std::move(schedule.exporter_secret);
    encapsulated_key_ = std::move(encapsulated_key);
    nonce_length_ = nonce_length;
    tag_length_ = tag_length;
    max_seq_ = configured_max_seq;
    sequence_ = 0;
    valid_ = true;
    locked_ = false;
    return Status::Ok;
}

Status Context::SetupReceiver(const Suite& suite, Mode mode, Kdf& kdf,
                              Aead* aead, Kem& kem, ByteView encapsulated_key,
                              ByteView recipient_private_key,
                              ByteView sender_public_key, ByteView info,
                              ByteView psk, ByteView psk_id,
                              const ContextOptions& options) {
    reset();

    std::uint64_t configured_max_seq = 0;
    std::size_t nonce_length = 0;
    std::size_t tag_length = 0;
    Status status =
        validate_setup(suite, mode, kdf, aead, kem, psk, psk_id, options,
                       configured_max_seq, nonce_length, tag_length);
    if (status != Status::Ok) {
        return status;
    }
    if (encapsulated_key.empty() || recipient_private_key.empty() ||
        sender_public_key.empty()) {
        return Status::InvalidArgument;
    }

    Bytes shared_secret(kem.shared_secret_length());
    if (!kem.auth_decap(encapsulated_key, recipient_private_key,
                        sender_public_key, MutableByteView(shared_secret))) {
        secure_zero(shared_secret);
        return Status::CryptoFailure;
    }

    KeyScheduleResult schedule;
    status = derive_key_schedule(suite, mode, kdf, ByteView(shared_secret),
                                 info, psk, psk_id, schedule);
    secure_zero(shared_secret);
    if (status != Status::Ok) {
        return status;
    }

    suite_ = suite;
    mode_ = mode;
    kdf_ = &kdf;
    aead_ = aead;
    kem_ = &kem;
    key_ = std::move(schedule.key);
    base_nonce_ = std::move(schedule.base_nonce);
    exporter_secret_ = std::move(schedule.exporter_secret);
    encapsulated_key_.assign(encapsulated_key.data(),
                             encapsulated_key.data() + encapsulated_key.size());
    nonce_length_ = nonce_length;
    tag_length_ = tag_length;
    max_seq_ = configured_max_seq;
    sequence_ = 0;
    valid_ = true;
    locked_ = false;
    return Status::Ok;
}

Status Context::Seal(ByteView aad, ByteView plaintext, Bytes& ciphertext) {
    if (!valid_) {
        return fail_and_clear(Status::InvalidContext, ciphertext);
    }
    if (suite_.aead_id == kAeadExportOnly) {
        return fail_and_clear(Status::ExportOnly, ciphertext);
    }
    if (locked_ || sequence_ >= max_seq_) {
        locked_ = true;
        return fail_and_clear(Status::MessageLimitReached, ciphertext);
    }
    if (aead_ == nullptr || base_nonce_.size() != nonce_length_) {
        return fail_and_clear(Status::InvalidContext, ciphertext);
    }

    Bytes nonce;
    const Status status = derive_nonce(ByteView(base_nonce_), sequence_, nonce);
    if (status != Status::Ok) {
        locked_ = true;
        return fail_and_clear(Status::MessageLimitReached, ciphertext);
    }

    Bytes ciphertext_part(plaintext.size());
    Bytes tag(tag_length_);
    if (!aead_->seal(ByteView(key_), ByteView(nonce), aad, plaintext,
                     MutableByteView(ciphertext_part), MutableByteView(tag))) {
        secure_zero(ciphertext_part);
        secure_zero(tag);
        return fail_and_clear(Status::CryptoFailure, ciphertext);
    }

    Bytes result;
    result.reserve(ciphertext_part.size() + tag.size());
    result.insert(result.end(), ciphertext_part.begin(), ciphertext_part.end());
    result.insert(result.end(), tag.begin(), tag.end());
    secure_zero(ciphertext_part);
    secure_zero(tag);
    ciphertext.swap(result);
    advance_sequence();
    return Status::Ok;
}

Status Context::Open(ByteView aad, ByteView ciphertext, Bytes& plaintext) {
    if (!valid_) {
        return fail_and_clear(Status::InvalidContext, plaintext);
    }
    if (suite_.aead_id == kAeadExportOnly) {
        return fail_and_clear(Status::ExportOnly, plaintext);
    }
    if (locked_ || sequence_ >= max_seq_) {
        locked_ = true;
        return fail_and_clear(Status::MessageLimitReached, plaintext);
    }
    if (aead_ == nullptr || base_nonce_.size() != nonce_length_ ||
        ciphertext.size() < tag_length_) {
        return fail_and_clear(Status::InvalidLength, plaintext);
    }

    Bytes nonce;
    const Status status = derive_nonce(ByteView(base_nonce_), sequence_, nonce);
    if (status != Status::Ok) {
        locked_ = true;
        return fail_and_clear(Status::MessageLimitReached, plaintext);
    }

    const std::size_t ciphertext_length = ciphertext.size() - tag_length_;
    const std::uint8_t* ciphertext_data = ciphertext.data();
    Bytes plaintext_result(ciphertext_length);
    if (!aead_->open(ByteView(key_), ByteView(nonce), aad,
                     ByteView(ciphertext_data, ciphertext_length),
                     ByteView(ciphertext_data + ciphertext_length, tag_length_),
                     MutableByteView(plaintext_result))) {
        secure_zero(plaintext_result);
        return fail_and_clear(Status::CryptoFailure, plaintext);
    }

    plaintext.swap(plaintext_result);
    advance_sequence();
    return Status::Ok;
}

Status Context::Export(ByteView exporter_context, std::size_t length,
                       Bytes& out) {
    if (!valid_ || kdf_ == nullptr) {
        return fail_and_clear(Status::InvalidContext, out);
    }
    if (length > 255U * kdf_->hash_length()) {
        return fail_and_clear(Status::InvalidLength, out);
    }
    return LabeledExpand(suite_, *kdf_, ByteView(exporter_secret_),
                         ByteView("sec", 3), exporter_context, length, out);
}

}  // namespace hpke
