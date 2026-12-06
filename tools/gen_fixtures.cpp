// Writes the catalogue of RPM v4 samples (tests/fixtures/*.rpm) and the
// manifest.tsv consumed by tests/run_cli_checks.sh.  Uses the same builder
// header as the in-process unit tests, so the black-box CLI suite exercises
// exactly the same attack samples.

#include "rpm_builder.hpp"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>

namespace {

bool writeFile(const std::string& path,
               const std::vector<std::uint8_t>& bytes) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream.is_open()) {
        std::cerr << "gen_fixtures: cannot write " << path << "\n";
        return false;
    }
    stream.write(reinterpret_cast<const char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(stream);
}

}  // namespace

int main(int argc, char** argv) {
    const std::string outputDir = argc > 1 ? argv[1] : "tests/fixtures";

    std::ofstream manifest(outputDir + "/manifest.tsv",
                           std::ios::trunc);
    if (!manifest.is_open()) {
        std::cerr << "gen_fixtures: cannot open manifest in " << outputDir
                  << "\n";
        return 1;
    }

    int written = 0;
    for (const rpmtest::FixtureInfo& info : rpmtest::fixtureCatalog()) {
        const std::vector<std::uint8_t> image =
            rpmtest::makeFixture(info.kind);
        const std::string path = outputDir + "/" + info.fileName;
        if (!writeFile(path, image)) {
            return 1;
        }
        manifest << info.fileName << '\t'
                 << (info.expectedCode != nullptr ? info.expectedCode : "-")
                 << '\t' << (info.shouldAccept ? "ok" : "attack") << '\t'
                 << info.description << '\n';
        ++written;
    }
    manifest.close();
    if (!manifest) {
        std::cerr << "gen_fixtures: failed writing manifest\n";
        return 1;
    }

    std::printf("gen_fixtures: wrote %d samples and manifest.tsv to %s\n",
                written, outputDir.c_str());
    return 0;
}
