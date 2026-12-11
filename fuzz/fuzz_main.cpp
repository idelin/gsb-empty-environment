#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

namespace {

bool run_file(const char* path) {
    std::FILE* file = path == nullptr ? stdin : std::fopen(path, "rb");
    if (file == nullptr) {
        std::perror(path);
        return false;
    }
    std::string data;
    char buffer[64 * 1024];
    while (true) {
        const std::size_t count = std::fread(buffer, 1, sizeof(buffer), file);
        data.append(buffer, count);
        if (count < sizeof(buffer)) {
            break;
        }
    }
    const bool ok = std::ferror(file) == 0;
    if (file != stdin) {
        std::fclose(file);
    }
    if (ok) {
        LLVMFuzzerTestOneInput(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
    }
    return ok;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 1) {
        return run_file(nullptr) ? 0 : 1;
    }
    for (int i = 1; i < argc; ++i) {
        if (!run_file(argv[i])) {
            return 1;
        }
    }
    return 0;
}
