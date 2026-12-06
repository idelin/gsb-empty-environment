// Writes every built-in CBFS sample (legal + malformed) to a directory so the
// auditor CLI can be exercised against real files and hex dumps.

#include "cbfs_sample_factory.hpp"

#include <cstdio>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>

namespace {

bool writeFile(const std::string& path, const std::vector<std::uint8_t>& data) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) {
        return false;
    }
    if (!data.empty()) {
        stream.write(reinterpret_cast<const char*>(data.data()),
                     static_cast<std::streamsize>(data.size()));
    }
    return static_cast<bool>(stream);
}

} // namespace

int main(int argc, char** argv) {
    std::string directory = argc >= 2 ? argv[1] : "cbfs-samples";
    if (::mkdir(directory.c_str(), 0755) != 0) {
        // Already exists is fine; any other error is reported on write.
    }

    const auto samples = cbfs_samples::buildAllSamples();
    int written = 0;
    for (const auto& [name, image] : samples) {
        const std::string path = directory + "/" + name;
        if (!writeFile(path, image)) {
            std::fprintf(stderr, "failed to write %s\n", path.c_str());
            return 1;
        }
        std::printf("wrote %s (%zu bytes)\n", path.c_str(), image.size());
        ++written;
    }
    std::printf("generated %d CBFS samples in %s\n", written, directory.c_str());
    return 0;
}
