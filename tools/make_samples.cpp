#include "../tests/dicom_builder.hpp"

#include <filesystem>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <system_error>

int main(int argc, char** argv) {
    const std::string outputDirectory = argc > 1 ? argv[1] : "dicom-samples";

    std::error_code error;
    std::filesystem::create_directories(outputDirectory, error);
    if (error) {
        std::cerr << "cannot create output directory " << outputDirectory << ": "
                  << error.message() << "\n";
        return 1;
    }

    int written = 0;
    for (const dcmtest::SampleFile& sample : dcmtest::allSampleFiles()) {
        const std::string path = outputDirectory + "/" + sample.fileName;
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        if (!output) {
            std::cerr << "cannot write " << path << "\n";
            return 1;
        }
        output.write(reinterpret_cast<const char*>(sample.bytes.data()),
                     static_cast<std::streamsize>(sample.bytes.size()));
        if (!output) {
            std::cerr << "failed writing " << path << "\n";
            return 1;
        }
        std::cout << path << " (" << sample.bytes.size() << " bytes)\n";
        ++written;
    }

    std::cout << "wrote " << written << " DICOM samples to " << outputDirectory << "\n";
    return 0;
}
