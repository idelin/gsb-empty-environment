#include "spdmv/sha2.hpp"

#include <cstring>

namespace spdmv {

namespace {

constexpr uint32_t K256[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

constexpr uint64_t K512[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL,
    0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL,
    0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL,
    0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL,
    0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL,
    0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL,
    0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL,
    0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL,
    0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL,
    0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL,
    0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL,
    0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL,
    0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL,
    0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL,
    0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL,
    0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL,
    0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL,
    0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL,
    0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL,
    0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL,
    0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL};

uint32_t rotr32(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }
uint64_t rotr64(uint64_t x, unsigned n) { return (x >> n) | (x << (64 - n)); }

void compress256(Sha2Context* ctx, const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
               (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
               (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
               static_cast<uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = ctx->state32[0];
    uint32_t b = ctx->state32[1];
    uint32_t c = ctx->state32[2];
    uint32_t d = ctx->state32[3];
    uint32_t e = ctx->state32[4];
    uint32_t f = ctx->state32[5];
    uint32_t g = ctx->state32[6];
    uint32_t h = ctx->state32[7];

    for (int i = 0; i < 64; ++i) {
        uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + K256[i] + w[i];
        uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    ctx->state32[0] += a;
    ctx->state32[1] += b;
    ctx->state32[2] += c;
    ctx->state32[3] += d;
    ctx->state32[4] += e;
    ctx->state32[5] += f;
    ctx->state32[6] += g;
    ctx->state32[7] += h;
}

void compress512(Sha2Context* ctx, const uint8_t block[128]) {
    uint64_t w[80];
    for (int i = 0; i < 16; ++i) {
        uint64_t word = 0;
        for (int j = 0; j < 8; ++j) {
            word = (word << 8) | block[i * 8 + j];
        }
        w[i] = word;
    }
    for (int i = 16; i < 80; ++i) {
        uint64_t s0 = rotr64(w[i - 15], 1) ^ rotr64(w[i - 15], 8) ^ (w[i - 15] >> 7);
        uint64_t s1 = rotr64(w[i - 2], 19) ^ rotr64(w[i - 2], 61) ^ (w[i - 2] >> 6);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint64_t a = ctx->state64[0];
    uint64_t b = ctx->state64[1];
    uint64_t c = ctx->state64[2];
    uint64_t d = ctx->state64[3];
    uint64_t e = ctx->state64[4];
    uint64_t f = ctx->state64[5];
    uint64_t g = ctx->state64[6];
    uint64_t h = ctx->state64[7];

    for (int i = 0; i < 80; ++i) {
        uint64_t s1 = rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
        uint64_t ch = (e & f) ^ ((~e) & g);
        uint64_t t1 = h + s1 + ch + K512[i] + w[i];
        uint64_t s0 = rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
        uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint64_t t2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    ctx->state64[0] += a;
    ctx->state64[1] += b;
    ctx->state64[2] += c;
    ctx->state64[3] += d;
    ctx->state64[4] += e;
    ctx->state64[5] += f;
    ctx->state64[6] += g;
    ctx->state64[7] += h;
}

}  // namespace

void sha2Init(Sha2Context* ctx, int variantBits) {
    std::memset(ctx, 0, sizeof(*ctx));
    ctx->variantBits = variantBits;
    if (variantBits == 256) {
        ctx->state32[0] = 0x6a09e667u;
        ctx->state32[1] = 0xbb67ae85u;
        ctx->state32[2] = 0x3c6ef372u;
        ctx->state32[3] = 0xa54ff53au;
        ctx->state32[4] = 0x510e527fu;
        ctx->state32[5] = 0x9b05688cu;
        ctx->state32[6] = 0x1f83d9abu;
        ctx->state32[7] = 0x5be0cd19u;
    } else {
        // SHA-384 initial state (FIPS 180-4), derived from the square roots
        // of the 9th..16th primes.
        ctx->state64[0] = 0xcbbb9d5dc1059ed8ULL;
        ctx->state64[1] = 0x629a292a367cd507ULL;
        ctx->state64[2] = 0x9159015a3070dd17ULL;
        ctx->state64[3] = 0x152fecd8f70e5939ULL;
        ctx->state64[4] = 0x67332667ffc00b31ULL;
        ctx->state64[5] = 0x8eb44a8768581511ULL;
        ctx->state64[6] = 0xdb0c2e0d64f98fa7ULL;
        ctx->state64[7] = 0x47b5481dbefa4fa4ULL;
    }
}

void sha2Update(Sha2Context* ctx, const uint8_t* data, size_t length) {
    const size_t blockSize = (ctx->variantBits == 256) ? 64u : 128u;
    ctx->bitLength += static_cast<uint64_t>(length) * 8u;

    if (ctx->bufferLength > 0) {
        size_t needed = blockSize - ctx->bufferLength;
        size_t take = length < needed ? length : needed;
        std::memcpy(ctx->buffer + ctx->bufferLength, data, take);
        ctx->bufferLength += take;
        data += take;
        length -= take;
        if (ctx->bufferLength == blockSize) {
            if (ctx->variantBits == 256) {
                compress256(ctx, ctx->buffer);
            } else {
                compress512(ctx, ctx->buffer);
            }
            ctx->bufferLength = 0;
        }
    }

    while (length >= blockSize) {
        if (ctx->variantBits == 256) {
            compress256(ctx, data);
        } else {
            compress512(ctx, data);
        }
        data += blockSize;
        length -= blockSize;
    }

    if (length > 0) {
        std::memcpy(ctx->buffer + ctx->bufferLength, data, length);
        ctx->bufferLength += length;
    }
}

void sha2Final(Sha2Context* ctx, uint8_t* output) {
    const bool is256 = (ctx->variantBits == 256);
    const size_t blockSize = is256 ? 64u : 128u;
    const size_t lengthFieldSize = is256 ? 8u : 16u;

    uint64_t bitLength = ctx->bitLength;

    // Append the 0x80 padding marker directly (it must not be counted in the
    // message bit length).
    ctx->buffer[ctx->bufferLength++] = 0x80;

    // If the length field does not fit in the current block, finalize this
    // block with zero padding and start a fresh one.
    if (ctx->bufferLength + lengthFieldSize > blockSize) {
        while (ctx->bufferLength < blockSize) {
            ctx->buffer[ctx->bufferLength++] = 0;
        }
        if (is256) {
            compress256(ctx, ctx->buffer);
        } else {
            compress512(ctx, ctx->buffer);
        }
        ctx->bufferLength = 0;
    }

    // Zero-pad up to the start of the length field.
    while (ctx->bufferLength < blockSize - lengthFieldSize) {
        ctx->buffer[ctx->bufferLength++] = 0;
    }

    // Write the big-endian message bit length.  For SHA-384 the 128-bit
    // length field has a zero high half (all realistic messages fit).
    if (is256) {
        for (int i = 0; i < 8; ++i) {
            ctx->buffer[blockSize - 8 + i] =
                static_cast<uint8_t>((bitLength >> (56 - 8 * i)) & 0xFFu);
        }
    } else {
        for (int i = 8; i < 16; ++i) {
            ctx->buffer[blockSize - 16 + i] = 0;
        }
        for (int i = 0; i < 8; ++i) {
            ctx->buffer[blockSize - 8 + i] =
                static_cast<uint8_t>((bitLength >> (56 - 8 * i)) & 0xFFu);
        }
    }

    if (is256) {
        compress256(ctx, ctx->buffer);
    } else {
        compress512(ctx, ctx->buffer);
    }

    if (is256) {
        for (int i = 0; i < 8; ++i) {
            output[i * 4] = static_cast<uint8_t>((ctx->state32[i] >> 24) & 0xFFu);
            output[i * 4 + 1] = static_cast<uint8_t>((ctx->state32[i] >> 16) & 0xFFu);
            output[i * 4 + 2] = static_cast<uint8_t>((ctx->state32[i] >> 8) & 0xFFu);
            output[i * 4 + 3] = static_cast<uint8_t>(ctx->state32[i] & 0xFFu);
        }
    } else {
        size_t outputWords = (ctx->variantBits == 384) ? 6u : 8u;
        for (size_t i = 0; i < outputWords; ++i) {
            for (int j = 0; j < 8; ++j) {
                output[i * 8 + j] =
                    static_cast<uint8_t>((ctx->state64[i] >> (56 - 8 * j)) & 0xFFu);
            }
        }
    }
}

Bytes sha256(const uint8_t* data, size_t length) {
    Sha2Context ctx;
    sha2Init(&ctx, 256);
    sha2Update(&ctx, data, length);
    Bytes out(32);
    sha2Final(&ctx, out.data());
    return out;
}

Bytes sha256(const Bytes& data) {
    return sha256(data.data(), data.size());
}

Bytes sha384(const uint8_t* data, size_t length) {
    Sha2Context ctx;
    sha2Init(&ctx, 384);
    sha2Update(&ctx, data, length);
    Bytes out(48);
    sha2Final(&ctx, out.data());
    return out;
}

Bytes sha384(const Bytes& data) {
    return sha384(data.data(), data.size());
}

// ---------------------------------------------------------------------------
// HashApi adapter + IncrementalHash / HMAC
// ---------------------------------------------------------------------------

namespace {

struct BuiltinHashCtx {
    Sha2Context sha;
    HashAlgo algo;
};

void* apiCreate(HashAlgo algo) {
    auto* ctx = new BuiltinHashCtx();
    ctx->algo = algo;
    sha2Init(&ctx->sha, algo == HashAlgo::Sha256 ? 256 : 384);
    return ctx;
}

void apiDestroy(void* raw) {
    delete static_cast<BuiltinHashCtx*>(raw);
}

void apiInit(void* raw, HashAlgo algo) {
    auto* ctx = static_cast<BuiltinHashCtx*>(raw);
    ctx->algo = algo;
    sha2Init(&ctx->sha, algo == HashAlgo::Sha256 ? 256 : 384);
}

void apiUpdate(void* raw, const uint8_t* data, size_t len) {
    auto* ctx = static_cast<BuiltinHashCtx*>(raw);
    sha2Update(&ctx->sha, data, len);
}

void apiFinalize(void* raw, uint8_t* out) {
    auto* ctx = static_cast<BuiltinHashCtx*>(raw);
    sha2Final(&ctx->sha, out);
}

HashApi g_builtinApi{apiCreate, apiDestroy, apiInit, apiUpdate, apiFinalize};

}  // namespace

const HashApi& builtinHashApi() {
    return g_builtinApi;
}

size_t hashDigestSize(HashAlgo algo) {
    return algo == HashAlgo::Sha256 ? 32u : 48u;
}

size_t hashBlockSize(HashAlgo algo) {
    return algo == HashAlgo::Sha256 ? 64u : 128u;
}

IncrementalHash::IncrementalHash(const HashApi& api, HashAlgo algo)
    : api_(&api), algo_(algo), ctx_(api.create(algo)) {}

IncrementalHash::~IncrementalHash() {
    if (ctx_ != nullptr && api_ != nullptr && api_->destroy != nullptr) {
        api_->destroy(ctx_);
    }
}

IncrementalHash::IncrementalHash(IncrementalHash&& other) noexcept
    : api_(other.api_), algo_(other.algo_), ctx_(other.ctx_) {
    other.ctx_ = nullptr;
}

IncrementalHash& IncrementalHash::operator=(IncrementalHash&& other) noexcept {
    if (this != &other) {
        if (ctx_ != nullptr && api_ != nullptr && api_->destroy != nullptr) {
            api_->destroy(ctx_);
        }
        api_ = other.api_;
        algo_ = other.algo_;
        ctx_ = other.ctx_;
        other.ctx_ = nullptr;
    }
    return *this;
}

void IncrementalHash::update(const uint8_t* data, size_t len) {
    api_->update(ctx_, data, len);
}

void IncrementalHash::update(const Bytes& data) {
    update(data.data(), data.size());
}

void IncrementalHash::finalize(uint8_t* out) const {
    // The callback finalizes the context; a fresh object is used when a
    // reusable digest is needed by callers.
    api_->finalize(ctx_, out);
}

Bytes IncrementalHash::finalize() {
    Bytes out(digestSize());
    api_->finalize(ctx_, out.data());
    return out;
}

Bytes hashOnce(const HashApi& api, HashAlgo algo, const uint8_t* data, size_t len) {
    IncrementalHash hasher(api, algo);
    hasher.update(data, len);
    return hasher.finalize();
}

Bytes hashOnce(const HashApi& api, HashAlgo algo, const Bytes& data) {
    return hashOnce(api, algo, data.data(), data.size());
}

Bytes hmacSha2(const HashApi& api, HashAlgo algo,
               const uint8_t* key, size_t keyLen,
               const uint8_t* message, size_t messageLen) {
    const size_t block = hashBlockSize(algo);
    Bytes normalizedKey(block, 0);
    if (keyLen > block) {
        Bytes keyHash = hashOnce(api, algo, key, keyLen);
        std::memcpy(normalizedKey.data(), keyHash.data(), keyHash.size());
    } else if (keyLen > 0) {
        std::memcpy(normalizedKey.data(), key, keyLen);
    }

    Bytes ipad(block, 0x36);
    Bytes opad(block, 0x5c);
    for (size_t i = 0; i < block; ++i) {
        ipad[i] ^= normalizedKey[i];
        opad[i] ^= normalizedKey[i];
    }

    Bytes innerInput;
    innerInput.reserve(block + messageLen);
    innerInput.insert(innerInput.end(), ipad.begin(), ipad.end());
    innerInput.insert(innerInput.end(), message, message + messageLen);
    Bytes innerDigest = hashOnce(api, algo, innerInput);

    Bytes outerInput;
    outerInput.reserve(block + innerDigest.size());
    outerInput.insert(outerInput.end(), opad.begin(), opad.end());
    outerInput.insert(outerInput.end(), innerDigest.begin(), innerDigest.end());
    return hashOnce(api, algo, outerInput);
}

Bytes hmacSha2(const HashApi& api, HashAlgo algo,
               const Bytes& key, const Bytes& message) {
    return hmacSha2(api, algo, key.data(), key.size(), message.data(), message.size());
}

}  // namespace spdmv
