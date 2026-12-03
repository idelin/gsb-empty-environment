#ifndef HPKE_HPKE_HPP
#define HPKE_HPKE_HPP

#include <cstddef>
#include <cstdint>
#include <vector>

namespace hpke {

inline constexpr std::uint16_t kKemP256 = 0x0010;
inline constexpr std::uint16_t kKemX25519 = 0x0020;
inline constexpr std::uint16_t kKdfHkdfSha256 = 0x0001;
inline constexpr std::uint16_t kKdfHkdfSha384 = 0x0002;
inline constexpr std::uint16_t kAeadAes128Gcm = 0x0001;
inline constexpr std::uint16_t kAeadAes256Gcm = 0x0002;
inline constexpr std::uint16_t kAeadChaCha20Poly1305 = 0x0003;
inline constexpr std::uint16_t kAeadExportOnly = 0xFFFF;

enum class Mode : std::uint8_t {
    Base = 0x00,
    Psk = 0x01,
    Auth = 0x02,
    AuthPsk = 0x03,
};

enum class Status : std::uint8_t {
    Ok = 0,
    InvalidSuite,
    UnsupportedMode,
    InvalidPsk,
    InvalidArgument,
    InvalidLength,
    InvalidContext,
    CallbackMismatch,
    InvalidCallback,
    CryptoFailure,
    ExportOnly,
    MessageLimitReached,
};

const char* status_message(Status status) noexcept;

struct Suite {
    std::uint16_t kem_id = 0;
    std::uint16_t kdf_id = 0;
    std::uint16_t aead_id = 0;
};

Status validate_suite(const Suite& suite) noexcept;
bool is_export_only(const Suite& suite) noexcept;
std::size_t key_length_for_aead(std::uint16_t aead_id) noexcept;
std::size_t nonce_length_for_aead(std::uint16_t aead_id) noexcept;
std::size_t tag_length_for_aead(std::uint16_t aead_id) noexcept;

class ByteView {
public:
    constexpr ByteView() noexcept = default;

    constexpr ByteView(const std::uint8_t* data, std::size_t size) noexcept
        : data_(data), size_(size) {}

    ByteView(const char* data, std::size_t size) noexcept
        : data_(reinterpret_cast<const std::uint8_t*>(data)), size_(size) {}

    template <std::size_t N>
    constexpr ByteView(const std::uint8_t (&data)[N]) noexcept
        : data_(data), size_(N) {}

    ByteView(const std::vector<std::uint8_t>& bytes) noexcept
        : data_(bytes.data()), size_(bytes.size()) {}

    const std::uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

class MutableByteView {
public:
    constexpr MutableByteView() noexcept = default;

    constexpr MutableByteView(std::uint8_t* data, std::size_t size) noexcept
        : data_(data), size_(size) {}

    template <std::size_t N>
    constexpr MutableByteView(std::uint8_t (&data)[N]) noexcept
        : data_(data), size_(N) {}

    MutableByteView(std::vector<std::uint8_t>& bytes) noexcept
        : data_(bytes.data()), size_(bytes.size()) {}

    std::uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }

private:
    std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

using Bytes = std::vector<std::uint8_t>;

class Kdf {
public:
    virtual ~Kdf() = default;

    virtual std::uint16_t kdf_id() const noexcept = 0;
    virtual std::size_t hash_length() const noexcept = 0;

    virtual bool extract(ByteView salt, ByteView ikm, MutableByteView out) = 0;
    virtual bool expand(ByteView prk, ByteView info, std::size_t length,
                        MutableByteView out) = 0;
};

class Aead {
public:
    virtual ~Aead() = default;

    virtual std::uint16_t aead_id() const noexcept = 0;
    virtual std::size_t key_length() const noexcept = 0;
    virtual std::size_t nonce_length() const noexcept = 0;
    virtual std::size_t tag_length() const noexcept = 0;

    virtual bool seal(ByteView key, ByteView nonce, ByteView aad,
                      ByteView plaintext, MutableByteView ciphertext,
                      MutableByteView tag) = 0;

    virtual bool open(ByteView key, ByteView nonce, ByteView aad,
                      ByteView ciphertext, ByteView tag,
                      MutableByteView plaintext) = 0;
};

class Kem {
public:
    virtual ~Kem() = default;

    virtual std::uint16_t kem_id() const noexcept = 0;
    virtual std::size_t encapsulated_key_length() const noexcept = 0;
    virtual std::size_t shared_secret_length() const noexcept = 0;

    // These callbacks must implement the RFC 9180 AuthEncap/AuthDecap
    // operations for the selected DHKEM. The key material is opaque to this
    // library and is validated by the injected KEM.
    virtual bool auth_encap(ByteView recipient_public_key,
                            ByteView sender_private_key,
                            MutableByteView encapsulated_key,
                            MutableByteView shared_secret) = 0;

    virtual bool auth_decap(ByteView encapsulated_key,
                            ByteView recipient_private_key,
                            ByteView sender_public_key,
                            MutableByteView shared_secret) = 0;
};

Status build_suite_id(const Suite& suite, Bytes& suite_id);

Status LabeledExtract(const Suite& suite, Kdf& kdf, ByteView salt,
                      ByteView label, ByteView ikm, Bytes& out);

Status LabeledExpand(const Suite& suite, Kdf& kdf, ByteView prk,
                     ByteView label, ByteView info, std::size_t length,
                     Bytes& out);

Status derive_nonce(ByteView base_nonce, std::uint64_t sequence,
                    Bytes& nonce);

struct KeyScheduleResult {
    Bytes key;
    Bytes base_nonce;
    Bytes exporter_secret;
};

Status derive_key_schedule(const Suite& suite, Mode mode, Kdf& kdf,
                           ByteView shared_secret, ByteView info, ByteView psk,
                           ByteView psk_id, KeyScheduleResult& out);

struct ContextOptions {
    // Zero selects the largest value representable by the callbacks and the
    // 64-bit sequence counter. Otherwise this is the exclusive sequence bound:
    // with max_seq == N, exactly sequence values 0..N-1 can be used and the
    // context locks permanently as soon as sequence N is reached.
    std::uint64_t max_seq = 0;
};

class Context {
public:
    Context() noexcept = default;
    ~Context() noexcept;

    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    Context(Context&& other) noexcept;
    Context& operator=(Context&& other) noexcept;

    Status SetupSender(const Suite& suite, Mode mode, Kdf& kdf, Aead* aead,
                       Kem& kem, ByteView recipient_public_key,
                       ByteView sender_private_key, ByteView info, ByteView psk,
                       ByteView psk_id,
                       const ContextOptions& options = ContextOptions());

    Status SetupReceiver(const Suite& suite, Mode mode, Kdf& kdf, Aead* aead,
                         Kem& kem, ByteView encapsulated_key,
                         ByteView recipient_private_key,
                         ByteView sender_public_key, ByteView info, ByteView psk,
                         ByteView psk_id,
                         const ContextOptions& options = ContextOptions());

    Status Seal(ByteView aad, ByteView plaintext, Bytes& ciphertext);
    Status Open(ByteView aad, ByteView ciphertext, Bytes& plaintext);
    Status Export(ByteView exporter_context, std::size_t length, Bytes& out);

    bool valid() const noexcept { return valid_; }
    bool locked() const noexcept { return locked_; }
    std::uint64_t sequence() const noexcept { return sequence_; }
    std::uint64_t max_seq() const noexcept { return max_seq_; }

    const Suite& suite() const noexcept { return suite_; }
    Mode mode() const noexcept { return mode_; }
    const Bytes& encapsulated_key() const noexcept {
        return encapsulated_key_;
    }

private:
    void reset() noexcept;
    void steal(Context& other) noexcept;
    void advance_sequence() noexcept;

    Suite suite_{};
    Mode mode_ = Mode::Base;
    Kdf* kdf_ = nullptr;
    Aead* aead_ = nullptr;
    Kem* kem_ = nullptr;
    Bytes key_;
    Bytes base_nonce_;
    Bytes exporter_secret_;
    Bytes encapsulated_key_;
    std::size_t nonce_length_ = 0;
    std::size_t tag_length_ = 0;
    std::uint64_t sequence_ = 0;
    std::uint64_t max_seq_ = 0;
    bool valid_ = false;
    bool locked_ = false;
};

using HpkeContext = Context;

}  // namespace hpke

#endif  // HPKE_HPKE_HPP
