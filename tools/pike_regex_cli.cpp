#include "pike_regex/pike_regex.hpp"

#include <iostream>
#include <string>

int main(int argc, char** argv) {
    bool full_match_mode = false;
    if (argc == 4 && std::string(argv[3]) == "--full") {
        full_match_mode = true;
    } else if (argc != 3) {
        std::cerr << "usage: pike_regex_cli <pattern> <text> [--full]\n";
        return 2;
    }

    const std::string pattern = argv[1];
    const std::string text = argv[2];
    pike_regex::Regex regex(pattern);
    if (!regex.valid()) {
        std::cout << "ERROR " << regex.error() << '\n';
        return 1;
    }

    pike_regex::Match match = full_match_mode ? regex.full_match(text) : regex.search(text);
    if (!match.found) {
        std::cout << "NOMATCH\n";
        return 0;
    }

    std::cout << "MATCH " << match.begin << ' ' << match.end << ' '
              << regex.capture_count();
    for (const pike_regex::Span& group : match.groups) {
        if (group.matched()) {
            std::cout << ' ' << group.begin << ' ' << group.end;
        } else {
            std::cout << " -1 -1";
        }
    }
    std::cout << '\n';
    return 0;
}
