// Generates the committed compliant + malicious WIM sample set into a
// directory (default: ./samples).  Every file is produced by the same
// deterministic builder used by the unit tests.

#include "wim_sample_builder.hpp"

#include <cstdio>
#include <string>

namespace {

struct SampleJob {
    const char* file;
    wim_sample::BuiltImage (*build)();
};

}  // namespace

int main(int argc, char** argv) {
    const std::string dir = (argc >= 2) ? std::string(argv[1]) : std::string("samples");

    const SampleJob jobs[] = {
        {"valid.wim", wim_sample::build_valid_rich},
        {"valid_uncompressed.wim", wim_sample::build_valid_uncompressed},
        {"mal_bad_magic.wim", wim_sample::mal_bad_magic},
        {"mal_bad_header_size.wim", wim_sample::mal_bad_header_size},
        {"mal_header_truncated.wim", wim_sample::mal_header_truncated},
        {"mal_offset_wrap.wim", wim_sample::mal_offset_wrap},
        {"mal_range_truncated.wim", wim_sample::mal_range_truncated},
        {"mal_overlap.wim", wim_sample::mal_overlap},
        {"mal_chunk_regression.wim", wim_sample::mal_chunk_regression},
        {"mal_chunk_offset_oob.wim", wim_sample::mal_chunk_offset_oob},
        {"mal_decompression_bomb.wim", wim_sample::mal_decompression_bomb},
        {"mal_dir_cycle.wim", wim_sample::mal_dir_cycle},
        {"mal_dir_self_loop.wim", wim_sample::mal_dir_self_loop},
        {"mal_dir_subdir_oob.wim", wim_sample::mal_dir_subdir_oob},
        {"mal_dir_bad_length.wim", wim_sample::mal_dir_bad_length},
        {"mal_lookup_table_size.wim", wim_sample::mal_lookup_table_size},
    };

    int failures = 0;
    for (const SampleJob& job : jobs) {
        wim_sample::BuiltImage image = job.build();
        const std::string path = dir + "/" + job.file;
        if (!wim_sample::write_built_image(path, image)) {
            std::fprintf(stderr, "failed to write %s\n", path.c_str());
            ++failures;
            continue;
        }
        std::printf("wrote %-32s %6zu bytes\n", job.file, image.bytes.size());
    }

    if (failures != 0) {
        std::fprintf(stderr, "sample generation finished with %d failure(s)\n", failures);
        return 1;
    }
    std::printf("generated %zu WIM samples in %s\n",
                sizeof(jobs) / sizeof(jobs[0]), dir.c_str());
    return 0;
}
