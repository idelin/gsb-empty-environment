// lua54_corpus_gen.cpp - Regenerates tests/corpus/*.luac and manifest.tsv from
// the shared scenario definitions. Usage: lua54-corpus-gen <output-dir>.

#include "lua54_corpus_scenarios.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    std::string outDir = (argc > 1) ? argv[1] : "tests/corpus";
    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);
    if (ec) {
        std::cerr << "failed to create corpus directory " << outDir << ": "
                  << ec.message() << '\n';
        return 2;
    }

    std::vector<lua54test::CorpusCase> cases = lua54test::buildCorpusCases();
    std::ofstream manifest(outDir + "/manifest.tsv", std::ios::trunc);
    if (!manifest) {
        std::cerr << "cannot write manifest in " << outDir << '\n';
        return 2;
    }

    std::size_t accepted = 0;
    for (const lua54test::CorpusCase& tc : cases) {
        std::ofstream chunk(outDir + "/" + tc.file,
                            std::ios::binary | std::ios::trunc);
        if (!chunk) {
            std::cerr << "cannot write corpus file " << tc.file << '\n';
            return 2;
        }
        chunk.write(reinterpret_cast<const char*>(tc.bytes.data()),
                    static_cast<std::streamsize>(tc.bytes.size()));
        if (!chunk) {
            std::cerr << "write failed for " << tc.file << '\n';
            return 2;
        }

        manifest << tc.file << '\t'
                 << (tc.expectAccepted ? "ok" : "reject") << '\t';
        if (tc.codes.empty()) {
            manifest << '-';
        } else {
            for (std::size_t i = 0; i < tc.codes.size(); ++i) {
                if (i) manifest << ',';
                manifest << tc.codes[i];
            }
        }
        manifest << '\t' << tc.description << '\n';
        if (tc.expectAccepted) ++accepted;
    }

    std::cout << "lua54-corpus-gen: wrote " << cases.size()
              << " chunks (" << accepted << " valid, "
              << (cases.size() - accepted) << " attack/tamper) to "
              << outDir << '\n';
    return 0;
}
