#include "yaml_stream.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::uint64_t rng_state = 0x123456789abcdefULL;

std::uint64_t next_random() {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

char random_char() {
    static const char alphabet[] =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
        " \t\n\r-: #[]{},'\"\\|>&*%.!_/";
    return alphabet[next_random() % (sizeof(alphabet) - 1)];
}

std::string make_input(std::uint64_t seed) {
    rng_state = seed ? seed : 1;
    std::string input;
    std::size_t length = static_cast<std::size_t>(next_random() % 320);
    input.reserve(length + 16);
    while (input.size() < length) {
        unsigned choice = static_cast<unsigned>(next_random() % 12);
        if (choice == 0) input += "---";
        else if (choice == 1) input += "...";
        else if (choice == 2) input += "\n  ";
        else if (choice == 3) input += "key: ";
        else if (choice == 4) input += "- ";
        else if (choice == 5) input += "[a, b]";
        else if (choice == 6) input += "{a: 1}";
        else if (choice == 7) input += "\"x\\n\"";
        else if (choice == 8) input += "'it''s'";
        else if (choice == 9) input += "|\\n  text\\n";
        else if (choice == 10) input += "&anchor *anchor";
        else input.push_back(random_char());
    }
    return input;
}

std::string canonical(const std::string& input, int mode, std::uint64_t seed) {
    std::string out;
    yamlstream::Parser parser([&](const yamlstream::Event& event) {
        out += std::to_string(static_cast<unsigned>(event.type));
        out += ':';
        out += std::to_string(event.span.begin.offset);
        out += '-';
        out += std::to_string(event.span.end.offset);
        out += ':';
        out += std::string(event.value);
        out += '\n';
    });

    bool failed = false;
    std::size_t pos = 0;
    if (mode == 0) {
        failed = !parser.feed(input);
    } else if (mode == 1) {
        while (pos < input.size() && !failed) {
            failed = !parser.feed(std::string_view(input.data() + pos, 1));
            ++pos;
        }
    } else {
        rng_state = seed ^ 0x9e3779b97f4a7c15ULL;
        static const std::size_t primes[] = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37};
        while (pos < input.size() && !failed) {
            std::size_t chunk = primes[next_random() % 12];
            chunk = std::min(chunk, input.size() - pos);
            failed = !parser.feed(std::string_view(input.data() + pos, chunk));
            pos += chunk;
        }
    }
    if (!failed) failed = !parser.finish();
    if (failed) {
        const auto& error = parser.error();
        out += "ERR ";
        out += yamlstream::error_code_name(error.code);
        out += ' ';
        out += std::to_string(error.at.offset);
        out += '\n';
    }
    return out;
}

} // namespace

int main(int argc, char** argv) {
    std::uint64_t iterations = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 20000;
    for (std::uint64_t seed = 1; seed <= iterations; ++seed) {
        std::string input = make_input(seed * 0x9e3779b97f4a7c15ULL);
        std::string whole = canonical(input, 0, seed);
        std::string bytes = canonical(input, 1, seed);
        std::string primes = canonical(input, 2, seed);
        if (whole != bytes || whole != primes) {
            std::fprintf(stderr, "MISMATCH seed=%llu input=%s\n",
                         static_cast<unsigned long long>(seed), input.c_str());
            std::fprintf(stderr, "--- whole ---\n%s\n--- bytes ---\n%s\n--- primes ---\n%s\n",
                         whole.c_str(), bytes.c_str(), primes.c_str());
            return 1;
        }
        if (seed % 5000 == 0) std::fprintf(stderr, "fuzz %llu\n",
                                            static_cast<unsigned long long>(seed));
    }
    std::printf("FUZZ OK %llu inputs x 3 chunkings\n",
                static_cast<unsigned long long>(iterations));
    return 0;
}
