#include "cbi/cbi_c.h"

#include "cbi/cbi.hpp"

#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>

struct cbi_index {
    cbi::Index index;
};

namespace {

cbi_status translate(cbi::BuildStatus status) {
    switch (status) {
        case cbi::BuildStatus::Ok: return CBI_OK;
        case cbi::BuildStatus::EmptyInput: return CBI_EMPTY_INPUT;
        case cbi::BuildStatus::DuplicateKey: return CBI_DUPLICATE_KEY;
        case cbi::BuildStatus::InvalidConfig: return CBI_INVALID_CONFIG;
        case cbi::BuildStatus::BadArgument: return CBI_BAD_ARGUMENT;
        case cbi::BuildStatus::ConstructionFailed: return CBI_CONSTRUCTION_FAILED;
        case cbi::BuildStatus::CorruptBlob: return CBI_CORRUPT_BLOB;
    }
    return CBI_CONSTRUCTION_FAILED;
}

cbi::KeyView to_view(const cbi_key* key) {
    return cbi::KeyView{reinterpret_cast<const std::uint8_t*>(key->data),
                        key->size};
}

}  // namespace

extern "C" cbi_status cbi_build(const cbi_key* keys, size_t n, uint64_t seed,
                              uint32_t fingerprint_bits, cbi_index** out) {
    if (out == nullptr) return CBI_BAD_ARGUMENT;
    *out = nullptr;
    if (keys == nullptr && n != 0) return CBI_BAD_ARGUMENT;

    std::vector<cbi::KeyView> views;
    if (n != 0) {
        views.reserve(n);
        for (size_t i = 0; i < n; ++i) views.push_back(to_view(&keys[i]));
    }

    cbi::BuildConfig config;
    config.seed = seed;
    config.fingerprint_bits = fingerprint_bits;

    cbi_index* handle = new (std::nothrow) cbi_index();
    if (handle == nullptr) return CBI_CONSTRUCTION_FAILED;

    const cbi::BuildStatus status = cbi::Index::build(
        std::span<const cbi::KeyView>(views.data(), views.size()), config,
        handle->index);
    if (status != cbi::BuildStatus::Ok) {
        delete handle;
        return translate(status);
    }
    *out = handle;
    return CBI_OK;
}

extern "C" cbi_status cbi_build_blob(const uint8_t* data, size_t data_len,
                                     const uint64_t* offsets, size_t n,
                                     uint64_t seed, uint32_t fingerprint_bits,
                                     cbi_index** out) {
    if (out == nullptr || offsets == nullptr) return CBI_BAD_ARGUMENT;
    *out = nullptr;

    std::vector<std::uint64_t> offset_copy(n + 1);
    for (size_t i = 0; i <= n; ++i) offset_copy[i] = offsets[i];

    cbi::BuildConfig config;
    config.seed = seed;
    config.fingerprint_bits = fingerprint_bits;

    cbi_index* handle = new (std::nothrow) cbi_index();
    if (handle == nullptr) return CBI_CONSTRUCTION_FAILED;

    const cbi::BuildStatus status = cbi::Index::build_blob(
        std::span<const std::uint8_t>(data, data_len),
        std::span<const std::uint64_t>(offset_copy.data(), offset_copy.size()),
        config, handle->index);
    if (status != cbi::BuildStatus::Ok) {
        delete handle;
        return translate(status);
    }
    *out = handle;
    return CBI_OK;
}

extern "C" int cbi_lookup(const cbi_index* index, const cbi_key* key,
                          uint32_t* id) {
    if (index == nullptr || key == nullptr) return 0;
    std::uint32_t slot = 0;
    const bool found = index->index.lookup(to_view(key), &slot);
    if (found && id != nullptr) *id = slot;
    return found ? 1 : 0;
}

extern "C" uint32_t cbi_map(const cbi_index* index, const cbi_key* key) {
    if (index == nullptr || key == nullptr) return UINT32_MAX;
    return index->index.map(to_view(key));
}

extern "C" size_t cbi_size(const cbi_index* index) {
    return index == nullptr ? 0 : static_cast<size_t>(index->index.size());
}

extern "C" size_t cbi_blob_size(const cbi_index* index) {
    return index == nullptr ? 0 : index->index.blob().size();
}

extern "C" uint32_t cbi_fingerprint_bits(const cbi_index* index) {
    return index == nullptr ? 0 : index->index.view().fingerprint_bits();
}

extern "C" cbi_status cbi_serialize(const cbi_index* index,
                                   uint8_t** out_buffer,
                                   size_t* out_length) {
    if (index == nullptr || out_buffer == nullptr || out_length == nullptr) {
        return CBI_BAD_ARGUMENT;
    }
    const std::vector<std::uint8_t>& blob = index->index.blob();
    std::uint8_t* buffer =
        static_cast<std::uint8_t*>(std::malloc(blob.size() == 0 ? 1 : blob.size()));
    if (buffer == nullptr) return CBI_CONSTRUCTION_FAILED;
    std::memcpy(buffer, blob.data(), blob.size());
    *out_buffer = buffer;
    *out_length = blob.size();
    return CBI_OK;
}

extern "C" cbi_status cbi_load(const uint8_t* buffer, size_t length,
                               cbi_index** out) {
    if (out == nullptr || buffer == nullptr || length == 0) {
        return CBI_BAD_ARGUMENT;
    }
    *out = nullptr;
    cbi_index* handle = new (std::nothrow) cbi_index();
    if (handle == nullptr) return CBI_CONSTRUCTION_FAILED;

    std::vector<std::uint8_t> blob(buffer, buffer + length);
    const cbi::BuildStatus status =
        cbi::Index::load(std::move(blob), handle->index);
    if (status != cbi::BuildStatus::Ok) {
        delete handle;
        return translate(status);
    }
    *out = handle;
    return CBI_OK;
}

extern "C" void cbi_free_buffer(void* buffer) { std::free(buffer); }

extern "C" void cbi_index_free(cbi_index* index) { delete index; }
