// kway-merge: command-line front-end for the gsb stable k-way merge engine.
//
// Merges one or more varlen frame files (see gsb/byte_view.hpp format) into a
// single ordered frame stream written to `-o` (stdout when omitted or `-`).
//
//   kway-merge [--fold-count] [--buffer BYTES] [-o OUT] INFILE...
//
// --fold-count  coalesces consecutive equal-key groups and writes one frame
//               per group whose value is the little-endian u64 record count.
//
// Pure C++20 standard library only.

#include "gsb/kway_merge.hpp"
#include "gsb/record_stream.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

using namespace gsb;

namespace {

class BufferedFrameOutput {
public:
    explicit BufferedFrameOutput(FILE* out) : out_(out) {
        buffer_.reserve(1u << 20);
    }

    void write_frame(ByteView key, ByteView value) {
        frame_.clear();
        encode_frame(frame_, key, value);
        buffer_.insert(buffer_.end(), frame_.begin(), frame_.end());
        if (buffer_.size() >= kFlushThreshold) flush();
    }

    void flush() {
        if (!buffer_.empty()) {
            const std::size_t written =
                std::fwrite(buffer_.data(), 1, buffer_.size(), out_);
            if (written != buffer_.size()) {
                throw std::runtime_error("kway-merge: short write to output");
            }
            buffer_.clear();
        }
    }

    ~BufferedFrameOutput() { flush(); }

private:
    static constexpr std::size_t kFlushThreshold = 1u << 20;
    FILE* out_;
    std::vector<std::uint8_t> buffer_;
    std::vector<std::uint8_t> frame_;
};

struct RawSink {
    BufferedFrameOutput& output;
    void on_record(const RecordView& record, std::uint32_t /*source*/) {
        output.write_frame(record.key.view(), record.value);
    }
};

// Fold callback state: emits one count frame per equal-key run.
class FoldCountWriter {
public:
    explicit FoldCountWriter(BufferedFrameOutput& output) : output_(output) {}

    void on_fold(const KeyRef& key, const RecordView& /*record*/,
                 std::uint32_t /*source*/, FoldPhase phase) {
        if (phase == FoldPhase::GroupStart) {
            flush_group();
            group_key_.assign(key.data, key.data + key.size);
            count_ = 1;
            has_group_ = true;
        } else {
            ++count_;
        }
    }

    void flush_group() {
        if (!has_group_) return;
        std::vector<std::uint8_t> value(8);
        store_u64le(value.data(), count_);
        output_.write_frame(ByteView{group_key_.data(), group_key_.size()},
                            ByteView{value.data(), value.size()});
        has_group_ = false;
        count_ = 0;
    }

    ~FoldCountWriter() { flush_group(); }

private:
    BufferedFrameOutput& output_;
    std::vector<std::uint8_t> group_key_;
    std::uint64_t count_ = 0;
    bool has_group_ = false;
};

void print_usage(FILE* stream, const char* program) {
    std::fprintf(stream,
                 "Usage: %s [--fold-count] [--buffer BYTES] [-o OUT] INFILE...\n"
                 "Stable k-way merge of gsb varlen frame files.\n",
                 program);
}

}  // namespace

int main(int argc, char** argv) {
    std::string output_path;
    std::vector<std::string> input_paths;
    std::size_t buffer_bytes = FileFrameStream::kDefaultBufferBytes;
    bool fold_count = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            print_usage(stdout, argv[0]);
            return 0;
        } else if (arg == "--fold-count") {
            fold_count = true;
        } else if (arg == "--buffer") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for --buffer\n");
                return 2;
            }
            buffer_bytes = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
            if (buffer_bytes == 0) buffer_bytes = FileFrameStream::kDefaultBufferBytes;
        } else if (arg == "-o") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for -o\n");
                return 2;
            }
            output_path = argv[++i];
        } else if (arg.rfind("--buffer=", 0) == 0) {
            buffer_bytes = static_cast<std::size_t>(
                std::strtoull(arg.substr(9).c_str(), nullptr, 10));
        } else if (arg.rfind("-o", 0) == 0 && arg.size() > 2) {
            output_path = arg.substr(2);
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "unknown option: %s\n", arg.c_str());
            print_usage(stderr, argv[0]);
            return 2;
        } else {
            input_paths.push_back(arg);
        }
    }

    if (input_paths.empty()) {
        std::fprintf(stderr, "error: at least one input file is required\n");
        print_usage(stderr, argv[0]);
        return 2;
    }

    FILE* output_file = stdout;
    bool owns_output = false;
    if (!output_path.empty() && output_path != "-") {
        output_file = std::fopen(output_path.c_str(), "wb");
        if (output_file == nullptr) {
            std::fprintf(stderr, "error: cannot open output '%s'\n", output_path.c_str());
            return 3;
        }
        owns_output = true;
    }

    int exit_code = 0;
    try {
        std::vector<FileFrameStream> streams;
        streams.reserve(input_paths.size());
        for (const std::string& path : input_paths) {
            streams.emplace_back(path, buffer_bytes);
        }
        std::span<FileFrameStream> span_streams{streams};
        BufferedFrameOutput output(output_file);
        MergeStats stats;

        if (fold_count) {
            FoldCountWriter writer(output);
            const std::uint64_t n = merge_kway_fold(
                span_streams,
                [&](const KeyRef& key, const RecordView& record,
                    std::uint32_t source, FoldPhase phase) {
                    writer.on_fold(key, record, source, phase);
                },
                LexicographicKeyCompare{}, &stats);
            writer.flush_group();
            std::fprintf(stderr,
                         "kway-merge: merged %llu records from %zu streams "
                         "(shortcuts=%llu settles=%llu)\n",
                         (unsigned long long)n, input_paths.size(),
                         (unsigned long long)stats.streak_shortcuts,
                         (unsigned long long)stats.heap_settles);
        } else {
            RawSink sink{output};
            const std::uint64_t n = merge_kway(span_streams, sink,
                                              LexicographicKeyCompare{}, &stats);
            output.flush();
            std::fprintf(stderr,
                         "kway-merge: merged %llu records from %zu streams "
                         "(shortcuts=%llu settles=%llu)\n",
                         (unsigned long long)n, input_paths.size(),
                         (unsigned long long)stats.streak_shortcuts,
                         (unsigned long long)stats.heap_settles);
        }
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "kway-merge: %s\n", ex.what());
        exit_code = 1;
    }

    if (owns_output) {
        if (std::fclose(output_file) != 0 && exit_code == 0) exit_code = 4;
    }
    return exit_code;
}
