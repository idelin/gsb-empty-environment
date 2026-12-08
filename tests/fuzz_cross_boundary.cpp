#include "gguf_support.hpp"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

using namespace gguf_stream_test;
using gguf_stream::Config;
using gguf_stream::ErrorCode;
using gguf_stream::Status;

namespace {

void write_header(BinaryWriter& writer, uint32_t version, uint64_t tensors,
                   uint64_t metadata) {
    writer.u32(gguf_stream::kGgufMagic);
    writer.u32(version);
    writer.u64(tensors);
    writer.u64(metadata);
}

InputBytes make_deep_seed(uint32_t depth) {
    BinaryWriter writer;
    write_header(writer, 3, 0, 1);
    writer.string("deep");
    writer.u32(static_cast<uint32_t>(gguf_stream::ValueType::Array));
    for (uint32_t level = 1; level <= depth; ++level) {
        if (level < depth) {
            writer.u32(static_cast<uint32_t>(gguf_stream::ValueType::Array));
            writer.u64(1);
        } else {
            writer.u32(static_cast<uint32_t>(gguf_stream::ValueType::UInt8));
            writer.u64(2);
            writer.u8(1);
            writer.u8(2);
        }
    }
    InputBytes result = std::move(writer.data);
    while (result.size() % gguf_stream::kDefaultAlignment != 0) {
        result.push_back(std::byte{0});
    }
    return result;
}

std::vector<InputBytes> make_corpus() {
    std::vector<InputBytes> corpus;
    corpus.push_back({});

    BinaryWriter truncated_magic;
    truncated_magic.u8(0x47);
    truncated_magic.u8(0x47);
    corpus.push_back(std::move(truncated_magic.data));

    BinaryWriter empty_model;
    write_header(empty_model, 3, 0, 0);
    InputBytes padded_empty = std::move(empty_model.data);
    while (padded_empty.size() % 32 != 0) padded_empty.push_back(std::byte{0});
    corpus.push_back(std::move(padded_empty));

    BinaryWriter tensor_model;
    write_header(tensor_model, 3, 1, 0);
    tensor_model.string("w");
    tensor_model.u32(1);
    tensor_model.u64(16);
    tensor_model.u32(0);
    tensor_model.u64(0);
    InputBytes tensor_bytes = std::move(tensor_model.data);
    while (tensor_bytes.size() % 32 != 0) tensor_bytes.push_back(std::byte{0});
    for (size_t i = 0; i < 64; ++i) {
        tensor_bytes.push_back(static_cast<std::byte>((i * 17u + 5u) & 0xFFu));
    }
    corpus.push_back(std::move(tensor_bytes));

    BinaryWriter metadata_model;
    write_header(metadata_model, 3, 0, 3);
    metadata_model.string("general.architecture");
    metadata_model.u32(8);
    metadata_model.string("llama");
    metadata_model.string("flag");
    metadata_model.u32(7);
    metadata_model.u8(1);
    metadata_model.string("tokens");
    metadata_model.u32(9);
    metadata_model.u32(8);
    metadata_model.u64(2);
    metadata_model.string("a");
    metadata_model.string("\xe4\xb8\xad");
    InputBytes metadata_bytes = std::move(metadata_model.data);
    while (metadata_bytes.size() % 32 != 0) metadata_bytes.push_back(std::byte{0});
    corpus.push_back(std::move(metadata_bytes));

    corpus.push_back(make_deep_seed(16));
    corpus.push_back(make_deep_seed(17));
    corpus.push_back(make_deep_seed(32));

    BinaryWriter huge_array;
    write_header(huge_array, 3, 0, 1);
    huge_array.string("x");
    huge_array.u32(9);
    huge_array.u32(0);
    huge_array.u64(UINT64_MAX);
    corpus.push_back(std::move(huge_array.data));

    BinaryWriter huge_header;
    write_header(huge_header, 3, UINT64_MAX, UINT64_MAX);
    corpus.push_back(std::move(huge_header.data));

    BinaryWriter bad_alignment;
    write_header(bad_alignment, 3, 0, 1);
    bad_alignment.string("general.alignment");
    bad_alignment.u32(4);
    bad_alignment.u32(17);
    corpus.push_back(std::move(bad_alignment.data));

    return corpus;
}

InputBytes mutate(InputBytes input, DeterministicRng& rng) {
    const int operations = 1 + static_cast<int>(rng.below(6));
    for (int operation = 0; operation < operations; ++operation) {
        const size_t choice = rng.below(5);
        if (choice == 0 && !input.empty()) {
            input[rng.below(input.size())] = static_cast<std::byte>(rng.next() & 0xFFu);
        } else if (choice == 1) {
            const size_t position = rng.below(input.size() + 1);
            input.insert(input.begin() + static_cast<ptrdiff_t>(position),
                         static_cast<std::byte>(rng.next() & 0xFFu));
        } else if (choice == 2 && !input.empty()) {
            input.erase(input.begin() + static_cast<ptrdiff_t>(rng.below(input.size())));
        } else if (choice == 3 && !input.empty()) {
            input.resize(rng.below(input.size() + 1));
        } else {
            input.push_back(static_cast<std::byte>(rng.next() & 0xFFu));
        }
    }
    return input;
}

bool equivalent_results(const RunResult& expected, const RunResult& actual,
                        std::string& difference) {
    if (expected.finish_status != actual.finish_status ||
        expected.error.code != actual.error.code ||
        expected.error.offset != actual.error.offset) {
        difference = "terminal mismatch: finish=" +
                     std::to_string(static_cast<int>(expected.finish_status)) + "/" +
                     std::to_string(static_cast<int>(actual.finish_status)) +
                     " error=" + std::to_string(static_cast<int>(expected.error.code)) +
                     "/" + std::to_string(static_cast<int>(actual.error.code)) +
                     " offset=" + std::to_string(expected.error.offset) + "/" +
                     std::to_string(actual.error.offset);
        return false;
    }
    return same_event_stream(expected.events, actual.events, &difference);
}

int run_boundary_cuts(const InputBytes& input, const Config& config, uint64_t seed) {
    const RunResult one_shot = run_stream(input, config);
    const size_t stride = std::max<size_t>(1, input.size() / 32);
    for (size_t cut = 1; cut < input.size(); cut += stride) {
        RunResult split = run_stream(input, config, {cut, input.size() - cut});
        std::string difference;
        if (!equivalent_results(one_shot, split, difference)) {
            std::cerr << "boundary cut mismatch seed=" << seed << " cut=" << cut
                      << " size=" << input.size() << ": " << difference << '\n';
            return 1;
        }
    }
    return 0;
}

}  // namespace

int main() {
    uint64_t iterations = 20000;
    if (const char* environment = std::getenv("GGUF_FUZZ_ITERATIONS")) {
        iterations = static_cast<uint64_t>(std::strtoull(environment, nullptr, 10));
    }

    Config config;
    DeterministicRng rng(0xD1B54A32D192ED03ULL);
    const std::vector<InputBytes> corpus = make_corpus();

    for (size_t seed_index = 0; seed_index < corpus.size(); ++seed_index) {
        if (run_boundary_cuts(corpus[seed_index], config, seed_index) != 0) {
            return 1;
        }
    }

    for (uint64_t iteration = 0; iteration < iterations; ++iteration) {
        InputBytes input;
        if (iteration % 3 == 0 && !corpus.empty()) {
            InputBytes seed = corpus[rng.below(corpus.size())];
            input = mutate(std::move(seed), rng);
        } else {
            const size_t length = rng.below(257);
            input.resize(length);
            for (std::byte& byte : input) {
                byte = static_cast<std::byte>(rng.next() & 0xFFu);
            }
        }

        const RunResult one_shot = run_stream(input, config);
        const RunResult random_chunks = run_random_chunks(
            input, config, 0x9E3779B97F4A7C15ULL + iteration);
        std::string difference;
        if (!equivalent_results(one_shot, random_chunks, difference)) {
            std::cerr << "random fuzz mismatch at iteration " << iteration
                      << " size=" << input.size() << ": " << difference << '\n';
            return 1;
        }

        if (iteration % 64 == 0) {
            const RunResult byte_by_byte = run_stream(input, config, {1});
            if (!equivalent_results(one_shot, byte_by_byte, difference)) {
                std::cerr << "byte-wise fuzz mismatch at iteration " << iteration
                          << " size=" << input.size() << ": " << difference << '\n';
                return 1;
            }
        }

        if (iteration != 0 && iteration % 5000 == 0) {
            std::cerr << "cross-boundary fuzz progress: " << iteration << '\n';
        }
    }

    std::cout << "cross-boundary fuzz passed: " << iterations << " randomized cases\n";
    return 0;
}
