#include "bpe/bpe_c.h"
#include "bpe/bpe.hpp"

#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

struct bpe_vocab {
    bpe::Vocab vocab;
    explicit bpe_vocab(bpe::Vocab v) : vocab(std::move(v)) {}
};

extern "C" BPE_API bpe_vocab* bpe_vocab_load(const char* path,
                                             char* err, size_t err_cap) {
    auto writeError = [&](const char* message) {
        if (err != nullptr && err_cap > 0) {
            std::size_t len = std::strlen(message);
            if (len >= err_cap) len = err_cap - 1;
            std::memcpy(err, message, len);
            err[len] = '\0';
        }
    };
    if (path == nullptr) {
        writeError("bpe_vocab_load: null path");
        return nullptr;
    }
    try {
        bpe::Vocab vocab = bpe::Vocab::loadMergeFile(std::string(path));
        return new bpe_vocab(std::move(vocab));
    } catch (const std::exception& e) {
        writeError(e.what());
        return nullptr;
    } catch (...) {
        writeError("bpe_vocab_load: unknown error");
        return nullptr;
    }
}

extern "C" BPE_API void bpe_vocab_free(bpe_vocab* vocab) {
    delete vocab;
}

extern "C" BPE_API uint32_t bpe_vocab_rule_count(const bpe_vocab* vocab) {
    return vocab == nullptr ? 0u : vocab->vocab.ruleCount();
}

namespace {

int runEncode(const bpe_vocab* handle, const uint8_t* data, size_t len,
              std::vector<bpe::Token>* tokensOut) {
    if (handle == nullptr || data == nullptr) return BPE_ERR_ARGUMENT;
    if (len > static_cast<size_t>(UINT32_MAX)) return BPE_ERR_TOO_LARGE;
    try {
        bpe::Encoder encoder(handle->vocab);
        bpe::Scratch scratch;
        encoder.encodeInto(data, len, *tokensOut, scratch);
        return BPE_OK;
    } catch (const std::bad_alloc&) {
        return BPE_ERR_NOMEM;
    } catch (...) {
        return BPE_ERR_PARSE;
    }
}

} // namespace

extern "C" BPE_API int bpe_encode(const bpe_vocab* vocab,
                                 const uint8_t* data, size_t len,
                                 int32_t* ids, uint32_t* starts,
                                 uint32_t* ends, size_t cap) {
    std::vector<bpe::Token> tokens;
    int status = runEncode(vocab, data, len, &tokens);
    if (status != BPE_OK) return status;
    if (tokens.size() > static_cast<size_t>(INT32_MAX)) {
        return BPE_ERR_TOO_LARGE;
    }
    if (tokens.size() > cap) {
        return static_cast<int>(tokens.size());
    }
    for (size_t i = 0; i < tokens.size(); ++i) {
        if (ids != nullptr) ids[i] = static_cast<int32_t>(tokens[i].id);
        if (starts != nullptr) starts[i] = tokens[i].start;
        if (ends != nullptr) ends[i] = tokens[i].end;
    }
    return static_cast<int>(tokens.size());
}

extern "C" BPE_API int bpe_encode_alloc(const bpe_vocab* vocab,
                                       const uint8_t* data, size_t len,
                                       int32_t** out_ids,
                                       uint32_t** out_starts,
                                       uint32_t** out_ends,
                                       size_t* out_count) {
    if (out_ids == nullptr || out_starts == nullptr || out_ends == nullptr ||
        out_count == nullptr) {
        return BPE_ERR_ARGUMENT;
    }
    *out_ids = nullptr;
    *out_starts = nullptr;
    *out_ends = nullptr;
    *out_count = 0;

    std::vector<bpe::Token> tokens;
    int status = runEncode(vocab, data, len, &tokens);
    if (status != BPE_OK) return status;

    const size_t count = tokens.size();
    int32_t* ids = static_cast<int32_t*>(std::malloc(count * sizeof(int32_t)));
    uint32_t* starts =
        static_cast<uint32_t*>(std::malloc(count * sizeof(uint32_t)));
    uint32_t* ends =
        static_cast<uint32_t*>(std::malloc(count * sizeof(uint32_t)));
    if ((count != 0 && (ids == nullptr || starts == nullptr || ends == nullptr))) {
        std::free(ids);
        std::free(starts);
        std::free(ends);
        return BPE_ERR_NOMEM;
    }
    for (size_t i = 0; i < count; ++i) {
        ids[i] = static_cast<int32_t>(tokens[i].id);
        starts[i] = tokens[i].start;
        ends[i] = tokens[i].end;
    }
    *out_ids = ids;
    *out_starts = starts;
    *out_ends = ends;
    *out_count = count;
    return BPE_OK;
}

extern "C" BPE_API void bpe_free(void* ptr) { std::free(ptr); }

extern "C" BPE_API const char* bpe_version(void) { return bpe::version(); }
