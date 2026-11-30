#include "wg/noise.hpp"

#include "wg/cookie.hpp"

#include <array>
#include <cstring>

namespace wg {
namespace {

constexpr char kConstruction[] =
    "Noise_IKpsk2_25519_ChaChaPoly_BLAKE2s";
constexpr char kIdentifier[] = "WireGuard v1 zx2c4 Jason@zx2c4.com";

void hash_parts(const Hash32& hash, const std::uint8_t* first,
                std::size_t first_size, const std::uint8_t* second,
                std::size_t second_size, Hash& out) {
    std::vector<std::uint8_t> input(first_size + second_size);
    if (first_size > 0) {
        std::memcpy(input.data(), first, first_size);
    }
    if (second_size > 0) {
        std::memcpy(input.data() + first_size, second, second_size);
    }
    hash.hash(out.data(), input.data(), input.size());
    secure_zero(input.data(), input.size());
}

}  // namespace

NoiseHandshake::NoiseHandshake(const CryptoSuite& crypto,
                               const StaticKeyPair& local,
                               const Key& peer_static_public,
                               const Key& preshared_key)
    : crypto_(crypto),
      local_(local),
      peer_static_(peer_static_public),
      preshared_key_(preshared_key) {
    if (!crypto_.complete()) {
        state_ = State::Failed;
        return;
    }
    initialize();
}

NoiseHandshake::~NoiseHandshake() {
    clear_material();
}

NoiseHandshake::Snapshot NoiseHandshake::snapshot() const {
    Snapshot saved;
    saved.chaining_key = chaining_key_;
    saved.hash = hash_;
    saved.temp_key = temp_key_;
    saved.remote_ephemeral = remote_ephemeral_;
    saved.remote_static = remote_static_;
    saved.remote_index = remote_index_;
    saved.state = state_;
    return saved;
}

void NoiseHandshake::restore(const Snapshot& saved) {
    chaining_key_ = saved.chaining_key;
    hash_ = saved.hash;
    temp_key_ = saved.temp_key;
    remote_ephemeral_ = saved.remote_ephemeral;
    remote_static_ = saved.remote_static;
    remote_index_ = saved.remote_index;
    state_ = saved.state;
}

void NoiseHandshake::initialize() {
    Hash initial_chain{};
    crypto_.hash->hash(initial_chain.data(),
                       reinterpret_cast<const std::uint8_t*>(kConstruction),
                       sizeof(kConstruction) - 1U);
    chaining_key_ = initial_chain;
    hash_parts(*crypto_.hash, chaining_key_.data(), chaining_key_.size(),
               reinterpret_cast<const std::uint8_t*>(kIdentifier),
               sizeof(kIdentifier) - 1U, hash_);
    state_ = State::Initial;
}

void NoiseHandshake::mix_hash(const std::uint8_t* data, std::size_t size) {
    Hash updated{};
    hash_parts(*crypto_.hash, hash_.data(), hash_.size(), data, size,
               updated);
    hash_ = updated;
}

Key NoiseHandshake::hmac(const Key& key, const std::uint8_t* data,
                         std::size_t size) const {
    constexpr std::size_t kBlockSize = 64;
    std::array<std::uint8_t, kBlockSize> key_block{};
    if (key.size() > kBlockSize) {
        crypto_.hash->hash(key_block.data(), key.data(), key.size());
    } else {
        std::memcpy(key_block.data(), key.data(), key.size());
    }

    std::array<std::uint8_t, kBlockSize> inner_pad{};
    std::array<std::uint8_t, kBlockSize> outer_pad{};
    for (std::size_t i = 0; i < kBlockSize; ++i) {
        inner_pad[i] = static_cast<std::uint8_t>(key_block[i] ^ 0x36U);
        outer_pad[i] = static_cast<std::uint8_t>(key_block[i] ^ 0x5CU);
    }

    std::vector<std::uint8_t> inner(kBlockSize + size);
    std::memcpy(inner.data(), inner_pad.data(), kBlockSize);
    if (size > 0) {
        std::memcpy(inner.data() + kBlockSize, data, size);
    }
    Hash inner_hash{};
    crypto_.hash->hash(inner_hash.data(), inner.data(), inner.size());

    std::array<std::uint8_t, kBlockSize + kHashSize> outer{};
    std::memcpy(outer.data(), outer_pad.data(), kBlockSize);
    std::memcpy(outer.data() + kBlockSize, inner_hash.data(),
                inner_hash.size());
    Key result{};
    crypto_.hash->hash(result.data(), outer.data(), outer.size());

    secure_zero(key_block.data(), key_block.size());
    secure_zero(inner_pad.data(), inner_pad.size());
    secure_zero(outer_pad.data(), outer_pad.size());
    secure_zero(inner.data(), inner.size());
    secure_zero(inner_hash.data(), inner_hash.size());
    secure_zero(outer.data(), outer.size());
    return result;
}

Key NoiseHandshake::kdf1(const Key& chaining_key, const std::uint8_t* data,
                         std::size_t size) const {
    return hmac(chaining_key, data, size);
}

void NoiseHandshake::kdf2(const Key& chaining_key, const std::uint8_t* data,
                          std::size_t size, Key& out1, Key& out2) const {
    Key t0 = hmac(chaining_key, data, size);
    const std::uint8_t one = 1;
    Key t1 = hmac(t0, &one, 1);
    std::array<std::uint8_t, kKeySize + 1U> input2{};
    std::memcpy(input2.data(), t1.data(), t1.size());
    input2[kKeySize] = 2;
    Key t2 = hmac(t0, input2.data(), input2.size());
    out1 = t1;
    out2 = t2;
    secure_zero(t0.data(), t0.size());
    secure_zero(t1.data(), t1.size());
    secure_zero(t2.data(), t2.size());
    secure_zero(input2.data(), input2.size());
}

void NoiseHandshake::mix_key(const std::uint8_t* data, std::size_t size) {
    Key new_chain{};
    Key new_key{};
    kdf2(chaining_key_, data, size, new_chain, new_key);
    chaining_key_ = new_chain;
    temp_key_ = new_key;
    secure_zero(new_chain.data(), new_chain.size());
    secure_zero(new_key.data(), new_key.size());
}

bool NoiseHandshake::mix_dh(const Key& private_key,
                            const Key& public_key) {
    Key shared{};
    if (!crypto_.dh->shared_secret(shared, private_key, public_key)) {
        secure_zero(shared.data(), shared.size());
        return false;
    }
    mix_key(shared.data(), shared.size());
    secure_zero(shared.data(), shared.size());
    return true;
}

void NoiseHandshake::patch_mac1(std::vector<std::uint8_t>& packet,
                                std::size_t mac1_offset) const {
    const Mac mac1 =
        compute_mac1(*crypto_.hash, peer_static_,
                     ByteSpan(packet.data(), mac1_offset));
    std::memcpy(packet.data() + mac1_offset, mac1.data(), mac1.size());
}

void NoiseHandshake::patch_mac2(std::vector<std::uint8_t>& packet,
                                std::size_t mac2_offset,
                                const Mac* cookie) const {
    if (cookie == nullptr) {
        std::memset(packet.data() + mac2_offset, 0, kMacSize);
        return;
    }
    std::memcpy(packet.data() + mac2_offset, cookie->data(), cookie->size());
    const Mac computed =
        compute_mac2(*crypto_.hash, *cookie,
                     ByteSpan(packet.data(), mac2_offset));
    std::memcpy(packet.data() + mac2_offset, computed.data(),
                computed.size());
}

std::vector<std::uint8_t> NoiseHandshake::create_initiation(
    std::uint32_t sender_index, const Tai64n& timestamp, const Mac* cookie) {
    if (state_ != State::Initial) {
        return {};
    }

    crypto_.random->fill(ephemeral_private_.data(),
                         ephemeral_private_.size());
    if (!crypto_.dh->public_key(ephemeral_public_, ephemeral_private_)) {
        clear_material();
        return {};
    }
    local_index_ = sender_index;

    Key mixed_chain =
        kdf1(chaining_key_, ephemeral_public_.data(),
             ephemeral_public_.size());
    chaining_key_ = mixed_chain;
    secure_zero(mixed_chain.data(), mixed_chain.size());
    mix_hash(ephemeral_public_.data(), ephemeral_public_.size());

    if (!mix_dh(ephemeral_private_, peer_static_)) {
        clear_material();
        return {};
    }

    HandshakeInitiation message;
    message.sender_index = sender_index;
    message.ephemeral = ephemeral_public_;
    crypto_.aead->seal(message.encrypted_static.data(), temp_key_, 0,
                       hash_.data(), hash_.size(), local_.public_key.data(),
                       local_.public_key.size());
    mix_hash(message.encrypted_static.data(),
             message.encrypted_static.size());

    if (!mix_dh(local_.private_key, peer_static_)) {
        clear_material();
        return {};
    }

    crypto_.aead->seal(message.encrypted_timestamp.data(), temp_key_, 0,
                       hash_.data(), hash_.size(), timestamp.data(),
                       timestamp.size());
    mix_hash(message.encrypted_timestamp.data(),
             message.encrypted_timestamp.size());

    std::vector<std::uint8_t> packet = message.serialize();
    patch_mac1(packet, kInitiationMac1Offset);
    patch_mac2(packet, kInitiationMac2Offset, cookie);
    state_ = State::InitiationCreated;
    return packet;
}

bool NoiseHandshake::consume_initiation(ByteSpan packet,
                                        Key& learned_static,
                                        Tai64n& timestamp) {
    if (state_ != State::Initial) {
        return false;
    }
    HandshakeInitiation message;
    if (!HandshakeInitiation::parse(packet, message)) {
        return false;
    }

    const Snapshot saved = snapshot();
    remote_ephemeral_ = message.ephemeral;
    remote_index_ = message.sender_index;

    Key mixed_chain =
        kdf1(chaining_key_, remote_ephemeral_.data(),
             remote_ephemeral_.size());
    chaining_key_ = mixed_chain;
    secure_zero(mixed_chain.data(), mixed_chain.size());
    mix_hash(remote_ephemeral_.data(), remote_ephemeral_.size());

    if (!mix_dh(local_.private_key, remote_ephemeral_)) {
        restore(saved);
        return false;
    }

    Key decrypted_static{};
    if (!crypto_.aead->open(decrypted_static.data(), temp_key_, 0,
                            hash_.data(), hash_.size(),
                            message.encrypted_static.data(),
                            message.encrypted_static.size())) {
        secure_zero(decrypted_static.data(), decrypted_static.size());
        restore(saved);
        return false;
    }
    mix_hash(message.encrypted_static.data(),
             message.encrypted_static.size());

    if (!mix_dh(local_.private_key, decrypted_static)) {
        secure_zero(decrypted_static.data(), decrypted_static.size());
        restore(saved);
        return false;
    }

    Tai64n decrypted_timestamp{};
    if (!crypto_.aead->open(decrypted_timestamp.data(), temp_key_, 0,
                            hash_.data(), hash_.size(),
                            message.encrypted_timestamp.data(),
                            message.encrypted_timestamp.size())) {
        secure_zero(decrypted_static.data(), decrypted_static.size());
        secure_zero(decrypted_timestamp.data(),
                    decrypted_timestamp.size());
        restore(saved);
        return false;
    }
    mix_hash(message.encrypted_timestamp.data(),
             message.encrypted_timestamp.size());

    remote_static_ = decrypted_static;
    learned_static = decrypted_static;
    timestamp = decrypted_timestamp;
    state_ = State::InitiationConsumed;
    secure_zero(decrypted_static.data(), decrypted_static.size());
    secure_zero(decrypted_timestamp.data(), decrypted_timestamp.size());
    return true;
}

std::vector<std::uint8_t> NoiseHandshake::create_response(
    std::uint32_t sender_index, const Mac* cookie) {
    if (state_ != State::InitiationConsumed) {
        return {};
    }

    crypto_.random->fill(ephemeral_private_.data(),
                         ephemeral_private_.size());
    if (!crypto_.dh->public_key(ephemeral_public_, ephemeral_private_)) {
        clear_material();
        return {};
    }
    local_index_ = sender_index;

    Key mixed_chain =
        kdf1(chaining_key_, ephemeral_public_.data(),
             ephemeral_public_.size());
    chaining_key_ = mixed_chain;
    secure_zero(mixed_chain.data(), mixed_chain.size());
    mix_hash(ephemeral_public_.data(), ephemeral_public_.size());

    if (!mix_dh(ephemeral_private_, remote_ephemeral_)) {
        clear_material();
        return {};
    }
    if (!mix_dh(ephemeral_private_, remote_static_)) {
        clear_material();
        return {};
    }
    mix_key(preshared_key_.data(), preshared_key_.size());

    HandshakeResponse message;
    message.sender_index = sender_index;
    message.receiver_index = remote_index_;
    message.ephemeral = ephemeral_public_;
    crypto_.aead->seal(message.encrypted_empty.data(), temp_key_, 0,
                       hash_.data(), hash_.size(), nullptr, 0);
    mix_hash(message.encrypted_empty.data(),
             message.encrypted_empty.size());

    std::vector<std::uint8_t> packet = message.serialize();
    patch_mac1(packet, kResponseMac1Offset);
    patch_mac2(packet, kResponseMac2Offset, cookie);
    state_ = State::ResponseCreated;
    return packet;
}

bool NoiseHandshake::consume_response(ByteSpan packet) {
    if (state_ != State::InitiationCreated) {
        return false;
    }
    HandshakeResponse message;
    if (!HandshakeResponse::parse(packet, message)) {
        return false;
    }
    if (message.receiver_index != local_index_) {
        return false;
    }

    const Snapshot saved = snapshot();
    remote_index_ = message.sender_index;
    remote_ephemeral_ = message.ephemeral;

    Key mixed_chain =
        kdf1(chaining_key_, remote_ephemeral_.data(),
             remote_ephemeral_.size());
    chaining_key_ = mixed_chain;
    secure_zero(mixed_chain.data(), mixed_chain.size());
    mix_hash(remote_ephemeral_.data(), remote_ephemeral_.size());

    if (!mix_dh(ephemeral_private_, remote_ephemeral_)) {
        restore(saved);
        return false;
    }
    if (!mix_dh(local_.private_key, remote_ephemeral_)) {
        restore(saved);
        return false;
    }
    mix_key(preshared_key_.data(), preshared_key_.size());

    std::uint8_t empty_plaintext[1] = {0};
    if (!crypto_.aead->open(empty_plaintext, temp_key_, 0, hash_.data(),
                            hash_.size(), message.encrypted_empty.data(),
                            message.encrypted_empty.size())) {
        restore(saved);
        return false;
    }
    mix_hash(message.encrypted_empty.data(),
             message.encrypted_empty.size());

    state_ = State::ResponseConsumed;
    return true;
}

bool NoiseHandshake::take_transport_keys(bool initiator, Key& send_key,
                                         Key& recv_key) {
    if (state_ != State::ResponseCreated &&
        state_ != State::ResponseConsumed) {
        return false;
    }

    Key first{};
    Key second{};
    kdf2(chaining_key_, nullptr, 0, first, second);
    if (initiator) {
        send_key = first;
        recv_key = second;
    } else {
        send_key = second;
        recv_key = first;
    }
    secure_zero(first.data(), first.size());
    secure_zero(second.data(), second.size());
    clear_material();
    return true;
}

void NoiseHandshake::clear_material() noexcept {
    secure_zero(local_.private_key.data(), local_.private_key.size());
    secure_zero(local_.public_key.data(), local_.public_key.size());
    secure_zero(peer_static_.data(), peer_static_.size());
    secure_zero(preshared_key_.data(), preshared_key_.size());
    secure_zero(ephemeral_private_.data(), ephemeral_private_.size());
    secure_zero(ephemeral_public_.data(), ephemeral_public_.size());
    secure_zero(remote_ephemeral_.data(), remote_ephemeral_.size());
    secure_zero(remote_static_.data(), remote_static_.size());
    secure_zero(chaining_key_.data(), chaining_key_.size());
    secure_zero(hash_.data(), hash_.size());
    secure_zero(temp_key_.data(), temp_key_.size());
    local_index_ = 0;
    remote_index_ = 0;
    state_ = State::Failed;
}

}  // namespace wg
