// lmdb-make-samples: writes the two-class sample corpus (benign + malicious)
// into the directory given as argv[1] (default: ./samples).
#include "sample_factory.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

namespace {

bool write_file(const fs::path& path, const std::vector<uint8_t>& data) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        std::cerr << "cannot create " << path << '\n';
        return false;
    }
    out.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(out);
}

}  // namespace

int main(int argc, char** argv) {
    std::string out_dir = (argc > 1) ? argv[1] : "samples";

    auto samples = samplegen::build_all_samples();
    size_t written = 0;
    for (const auto& [relative_path, bytes] : samples) {
        fs::path target = fs::path(out_dir) / relative_path;
        if (!write_file(target, bytes)) return 1;
        std::cout << "wrote " << target.string() << " (" << bytes.size() << " bytes)\n";
        ++written;
    }
    std::cout << "lmdb-make-samples: wrote " << written << " sample images to "
              << out_dir << '\n';
    return 0;
}
