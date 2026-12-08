#include "npy_stream/npy_stream.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

struct State {
    std::uint64_t bytes = 0;
    std::uint64_t checksum = 0;
};

bool on_slice(void* context, const npy_stream::FrameView&,
              const npy_stream::SliceView& slice) noexcept {
    auto* state = static_cast<State*>(context);
    state->bytes += slice.size;
    if (slice.size >= 8) {
        const std::uint8_t* data = slice.data;
        for (std::size_t i = 0; i < slice.size; i += 8) {
            std::uint64_t word = 0;
            std::memcpy(&word, data + i, 8);
            state->checksum += word;
        }
    }
    return true;
}

std::vector<std::uint8_t> make_frame(std::uint64_t rows, std::uint64_t cols) {
    const char* dict =
        "{'descr': '<f8', 'fortran_order': False, 'shape': (" ;
    std::string shape = std::to_string(rows) + ", " + std::to_string(cols) +
                        "), }";
    std::string text = std::string(dict) + shape;
    std::size_t header_size = text.size() + 1;
    header_size = ((header_size + 63) / 64) * 64;
    text.append(header_size - text.size() - 1, ' ');
    text.push_back('\n');

    std::vector<std::uint8_t> bytes;
    bytes.reserve(6 + 1 + 4 + text.size() +
                  static_cast<std::size_t>(rows * cols * 8));
    bytes.insert(bytes.end(), {0x93, 'N', 'U', 'M', 'P', 'Y', 2});
    bytes.push_back(static_cast<std::uint8_t>(header_size & 0xff));
    bytes.push_back(static_cast<std::uint8_t>((header_size >> 8) & 0xff));
    bytes.push_back(static_cast<std::uint8_t>((header_size >> 16) & 0xff));
    bytes.push_back(static_cast<std::uint8_t>((header_size >> 24) & 0xff));
    bytes.insert(bytes.end(), text.begin(), text.end());
    const std::size_t payload_offset = bytes.size();
    bytes.resize(bytes.size() +
                 static_cast<std::size_t>(rows * cols * 8));
    for (std::size_t i = payload_offset; i < bytes.size(); ++i) {
        bytes[i] = static_cast<std::uint8_t>(i);
    }
    return bytes;
}

}  // namespace

int main() {
    constexpr std::uint64_t rows = 4096;
    constexpr std::uint64_t cols = 2048;
    constexpr std::uint64_t payload_bytes = rows * cols * 8;
    std::vector<std::uint8_t> bytes = make_frame(rows, cols);

    State state;
    npy_stream::Callbacks callbacks;
    callbacks.context = &state;
    callbacks.on_slice = on_slice;

    npy_stream::Decoder decoder(callbacks, 2);
    const auto start = std::chrono::steady_clock::now();
    const bool ok = decoder.feed(bytes);
    const auto stop = std::chrono::steady_clock::now();
    const double seconds =
        std::chrono::duration<double>(stop - start).count();
    const double throughput =
        static_cast<double>(payload_bytes) / seconds / 1e9;

    std::printf("ok=%d frames=%llu bytes=%llu checksum=%llu "
                "payload=%.2f MiB time=%.4f s throughput=%.2f GB/s\n",
                ok ? 1 : 0,
                static_cast<unsigned long long>(decoder.frames_completed()),
                static_cast<unsigned long long>(state.bytes),
                static_cast<unsigned long long>(state.checksum),
                static_cast<double>(payload_bytes) / (1024.0 * 1024.0),
                seconds, throughput);
    return ok && state.bytes == payload_bytes && throughput >= 1.5 ? 0 : 1;
}
