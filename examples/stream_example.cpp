#include "grib2/stream_parser.hpp"

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <vector>

namespace {

class CountingObserver : public grib2::EventObserver {
public:
    std::uint64_t completed_messages = 0;
    std::uint64_t value_batches = 0;
    std::uint64_t decoded_values = 0;

    void on_message_end(const grib2::MessageEndInfo&) override { ++completed_messages; }

    void on_grid_values(const grib2::GridValueBatch& batch) override {
        ++value_batches;
        decoded_values += static_cast<std::uint64_t>(batch.values.size());
    }
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: grib2_example <file.grib2> [chunk-bytes]\n";
        return 1;
    }

    std::ifstream input(argv[1], std::ios::binary);
    if (!input) {
        std::cerr << "cannot open " << argv[1] << '\n';
        return 1;
    }

    const std::size_t chunk_size =
        argc > 2 ? static_cast<std::size_t>(std::strtoull(argv[2], nullptr, 10)) : 65536U;
    std::vector<std::uint8_t> buffer(chunk_size);
    CountingObserver observer;
    grib2::Grib2StreamParser parser(&observer);
    std::uint64_t bytes_read = 0;

    while (input) {
        input.read(reinterpret_cast<char*>(buffer.data()),
                   static_cast<std::streamsize>(buffer.size()));
        const std::streamsize read_count = input.gcount();
        if (read_count <= 0) {
            break;
        }
        bytes_read += static_cast<std::uint64_t>(read_count);
        const grib2::GribError error =
            parser.feed(buffer.data(), static_cast<std::size_t>(read_count));
        if (error) {
            std::cerr << grib2::error_code_name(error.code) << " at offset " << error.offset
                      << ": " << error.message << '\n';
            return 2;
        }
    }

    const grib2::GribError finish_error = parser.finish();
    if (finish_error) {
        std::cerr << grib2::error_code_name(finish_error.code) << " at offset "
                  << finish_error.offset << ": " << finish_error.message << '\n';
        return 2;
    }

    std::cout << "bytes=" << bytes_read << " messages=" << observer.completed_messages
              << " batches=" << observer.value_batches
              << " values=" << observer.decoded_values << '\n';
    return 0;
}
