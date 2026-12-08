#include "toml_stream.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>

namespace {

bool run_case(const char* name, std::string source) {
    toml_stream::Parser parser;
    const auto begin = std::chrono::steady_clock::now();
    constexpr std::size_t chunk_size = 64u * 1024u;
    for (std::size_t offset = 0; offset < source.size(); offset += chunk_size) {
        const std::size_t count =
            std::min(chunk_size, source.size() - offset);
        if (!parser.feed(std::string_view(source).substr(offset, count))) {
            std::fprintf(stderr, "parse failed\n");
            return false;
        }
    }
    if (!parser.finish()) {
        std::fprintf(stderr, "finish failed\n");
        return false;
    }
    const auto end = std::chrono::steady_clock::now();
    const double seconds =
        std::chrono::duration_cast<std::chrono::duration<double>>(end - begin)
            .count();
    const double megabytes = static_cast<double>(source.size()) /
                             (1024.0 * 1024.0);
    std::printf("%-20s %6.1f MiB in %.3f s = %6.1f MiB/s\n", name, megabytes,
                seconds,
                megabytes / seconds);
    return true;
}

} // namespace

int main() {
    constexpr std::size_t payload_size = 64u * 1024u * 1024u;

    std::string multiline;
    multiline.reserve(payload_size + 32);
    multiline += "payload = \"\"\"";
    multiline.append(payload_size, 'a');
    multiline += "\"\"\"\n";
    if (!run_case("multiline string", std::move(multiline))) {
        return 1;
    }

    std::string comment;
    comment.reserve(payload_size + 16);
    comment += '#';
    comment.append(payload_size, 'a');
    comment += '\n';
    if (!run_case("comment", std::move(comment))) {
        return 1;
    }

    std::string array;
    array.reserve(payload_size + 32);
    array += "values = [";
    while (array.size() < payload_size) {
        array += "1,";
    }
    array += "]\n";
    if (!run_case("small scalar array", std::move(array))) {
        return 1;
    }

    std::string datetimes;
    datetimes.reserve(payload_size + 32);
    datetimes += "values = [";
    while (datetimes.size() < payload_size) {
        datetimes += "1979-05-27T07:32:00Z,";
    }
    datetimes += "]\n";
    if (!run_case("datetime array", std::move(datetimes))) {
        return 1;
    }

    std::string floats;
    floats.reserve(payload_size + 32);
    floats += "values = [";
    while (floats.size() < payload_size) {
        floats += "+inf,";
    }
    floats += "]\n";
    if (!run_case("infinity array", std::move(floats))) {
        return 1;
    }
    return 0;
}
