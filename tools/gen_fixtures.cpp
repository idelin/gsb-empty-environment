// Generates the deterministic DMG-like fixture corpus and a manifest.tsv used
// by the file-based unit tests and manual CLI verification.

#include "samples.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    const std::string out_dir = argc > 1 ? argv[1]
                                          : "tests/fixtures/generated";

    std::error_code error;
    std::filesystem::create_directories(out_dir, error);
    if (error) {
        std::cerr << "gen_fixtures: cannot create directory " << out_dir
                  << ": " << error.message() << '\n';
        return 2;
    }

    std::ofstream manifest(out_dir + "/manifest.tsv",
                           std::ios::binary | std::ios::trunc);
    if (!manifest) {
        std::cerr << "gen_fixtures: cannot write manifest in " << out_dir
                  << '\n';
        return 2;
    }
    manifest << "file\texpect\trequired_code\tprofile\n";

    int written = 0;
    for (const dmgtest::SampleDef& def : dmgtest::sample_catalog()) {
        std::string sample_name(def.file);
        sample_name.erase(sample_name.size() - 4);  // strip ".dmg"
        const dmgtest::Bytes image = dmgtest::build_sample(sample_name);

        const std::string path = out_dir + "/" + def.file;
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) {
            std::cerr << "gen_fixtures: cannot write " << path << '\n';
            return 2;
        }
        if (!image.empty()) {
            out.write(reinterpret_cast<const char*>(image.data()),
                      static_cast<std::streamsize>(image.size()));
        }
        if (!out) {
            std::cerr << "gen_fixtures: failed writing " << path << '\n';
            return 2;
        }

        manifest << def.file << '\t' << def.expectation << '\t'
                 << def.required_code << '\t' << def.profile << '\n';
        ++written;
    }

    std::cout << "gen_fixtures: wrote " << written << " fixtures and "
              << "manifest.tsv to " << out_dir << '\n';
    return 0;
}
