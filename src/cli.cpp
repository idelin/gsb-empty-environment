#include "gsb/tridiagonal.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <memory>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#if defined(__APPLE__) || defined(__linux__)
#include <sys/resource.h>
#endif

namespace {

struct CliOptions {
    std::string inputPath;
    std::string eigenvaluesPath = "eigenvalues.txt";
    std::string vectorsPath = "eigenvectors.bin";
    std::string rangeText;
    bool binaryVectors = true;
    bool showHelp = false;
};

void printHelp(const char* program) {
    std::cout
        << "Usage: " << program << " solve [options]\n"
        << "\n"
        << "Reads a text tridiagonal matrix: n, then n diagonal values, then\n"
        << "n-1 or n off-diagonal values (the final LAPACK-style value is ignored).\n"
        << "\n"
        << "Options:\n"
        << "  --input=PATH          Input text file; '-' reads standard input.\n"
        << "  --eigenvalues=PATH    Ascending selected eigenvalues text (default: eigenvalues.txt).\n"
        << "  --vectors=PATH        Eigenvector matrix path (default: eigenvectors.bin).\n"
        << "                        Use '-' for raw binary doubles on stdout.\n"
        << "  --vector-format=bin   Raw column-major double records (default).\n"
        << "  --vector-format=text  One eigenvector per line, n whitespace doubles.\n"
        << "  --range=FIRST:LAST    One-based inclusive rank interval (default: all).\n"
        << "  --help                Show this help.\n";
}

bool parseRange(const std::string& text, gsb::ClosedRange& range) {
    const std::size_t colon = text.find(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 == text.size()) return false;
    try {
        const std::size_t first = static_cast<std::size_t>(std::stoull(text.substr(0, colon)));
        const std::size_t last = static_cast<std::size_t>(std::stoull(text.substr(colon + 1)));
        range = gsb::ClosedRange{first, last};
    } catch (...) {
        return false;
    }
    return true;
}

bool readMatrix(const std::string& path, std::vector<double>& diagonal,
                std::vector<double>& offDiagonal) {
    std::istream* input = nullptr;
    std::ifstream file;
    if (path == "-") {
        input = &std::cin;
    } else {
        file.open(path);
        if (!file) return false;
        input = &file;
    }

    long long nSigned = 0;
    if (!(*input >> nSigned) || nSigned <= 0) return false;
    const std::size_t n = static_cast<std::size_t>(nSigned);
    diagonal.resize(n);
    for (double& value : diagonal) {
        if (!(*input >> value)) return false;
    }

    std::vector<double> remaining;
    double value = 0.0;
    while (*input >> value) remaining.push_back(value);
    if (remaining.size() < n - 1) return false;
    offDiagonal.resize(n - 1);
    for (std::size_t i = 0; i < n - 1; ++i) offDiagonal[i] = remaining[i];
    return true;
}

class OstreamBinarySink final : public gsb::EigenvectorSink {
public:
    explicit OstreamBinarySink(std::ostream& stream) : stream_(stream) {}

    bool writeEigenvector(std::size_t outputIndex, std::size_t rankOneBased,
                          double eigenvalue, const double* vector, std::size_t order) override {
        (void)outputIndex;
        (void)rankOneBased;
        (void)eigenvalue;
        stream_.write(reinterpret_cast<const char*>(vector),
                      static_cast<std::streamsize>(order * sizeof(double)));
        return static_cast<bool>(stream_);
    }

    bool flush() override {
        stream_.flush();
        return static_cast<bool>(stream_);
    }

private:
    std::ostream& stream_;
};

class TextVectorSink final : public gsb::EigenvectorSink {
public:
    TextVectorSink(const std::string& path, std::ostream* stdoutStream) {
        if (path == "-") {
            stream_ = stdoutStream;
            ownsStream_ = false;
        } else {
            file_ = std::make_unique<std::ofstream>(path);
            if (!*file_) {
                error_ = "cannot open vector output: " + path;
            } else {
                stream_ = file_.get();
            }
            ownsStream_ = true;
        }
    }

    bool writeEigenvector(std::size_t outputIndex, std::size_t rankOneBased,
                           double eigenvalue, const double* vector, std::size_t order) override {
        (void)outputIndex;
        (void)rankOneBased;
        (void)eigenvalue;
        if (stream_ == nullptr) return false;
        (*stream_) << std::setprecision(17);
        for (std::size_t i = 0; i < order; ++i) {
            if (i != 0) *stream_ << ' ';
            *stream_ << vector[i];
        }
        *stream_ << '\n';
        return static_cast<bool>(*stream_);
    }

    bool flush() override {
        if (stream_ == nullptr) return false;
        stream_->flush();
        return static_cast<bool>(*stream_);
    }

    bool good() const { return stream_ != nullptr && static_cast<bool>(*stream_); }
    const std::string& error() const { return error_; }

private:
    std::unique_ptr<std::ofstream> file_;
    std::ostream* stream_ = nullptr;
    bool ownsStream_ = false;
    std::string error_;
};

double peakResidentMemoryMiB() {
#if defined(__APPLE__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        return static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);  // bytes on macOS
    }
#elif defined(__linux__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        return static_cast<double>(usage.ru_maxrss) / 1024.0;  // KiB on Linux
    }
#endif
    return -1.0;
}

}  // namespace

int main(int argc, char** argv) {
    CliOptions options;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--help" || argument == "-h") {
            options.showHelp = true;
        } else if (argument.rfind("--input=", 0) == 0) {
            options.inputPath = argument.substr(8);
        } else if (argument.rfind("--eigenvalues=", 0) == 0) {
            options.eigenvaluesPath = argument.substr(14);
        } else if (argument.rfind("--vectors=", 0) == 0) {
            options.vectorsPath = argument.substr(10);
        } else if (argument.rfind("--range=", 0) == 0) {
            options.rangeText = argument.substr(8);
        } else if (argument.rfind("--vector-format=", 0) == 0) {
            const std::string format = argument.substr(16);
            if (format == "binary" || format == "bin") options.binaryVectors = true;
            else if (format == "text") options.binaryVectors = false;
            else {
                std::cerr << "Unknown vector format: " << format << '\n';
                return static_cast<int>(gsb::ErrorCode::InvalidArgument);
            }
        } else if (argument == "solve") {
            continue;
        } else {
            std::cerr << "Unknown argument: " << argument << '\n';
            printHelp(argv[0]);
            return static_cast<int>(gsb::ErrorCode::InvalidArgument);
        }
    }

    if (options.showHelp || options.inputPath.empty()) {
        printHelp(argv[0]);
        return options.showHelp ? 0 : static_cast<int>(gsb::ErrorCode::InvalidArgument);
    }

    gsb::ClosedRange range{1, 1};
    gsb::SolveOptions solveOptions;
    if (!options.rangeText.empty()) {
        if (!parseRange(options.rangeText, range)) {
            std::cerr << "Invalid --range; expected FIRST:LAST with one-based ranks\n";
            return static_cast<int>(gsb::ErrorCode::InvalidRange);
        }
        solveOptions.hasRange = true;
        solveOptions.range = range;
    }

    std::vector<double> diagonal;
    std::vector<double> offDiagonal;
    if (!readMatrix(options.inputPath, diagonal, offDiagonal)) {
        std::cerr << "Failed to read matrix from " << options.inputPath
                  << " (expected n, n diagonal values, then n-1/n off-diagonal values)\n";
        return static_cast<int>(gsb::ErrorCode::InvalidArgument);
    }

    const std::size_t n = diagonal.size();
    std::vector<double> eigenvalues;
    std::vector<std::size_t> ranks;

    const auto startTime = std::chrono::steady_clock::now();
    gsb::ErrorCode code;

    if (options.binaryVectors) {
        if (options.vectorsPath == "-") {
            OstreamBinarySink sink(std::cout);
            code = gsb::solveTridiagonalStreaming(diagonal.data(), offDiagonal.data(), n,
                                                   solveOptions, sink, &eigenvalues, &ranks);
        } else {
            gsb::BinaryFileEigenvectorSink sink(options.vectorsPath);
            if (!sink.good()) {
                std::cerr << sink.error() << '\n';
                return static_cast<int>(gsb::ErrorCode::SinkFailure);
            }
            code = gsb::solveTridiagonalStreaming(diagonal.data(), offDiagonal.data(), n,
                                                   solveOptions, sink, &eigenvalues, &ranks);
            if (code == gsb::ErrorCode::Ok && !sink.good()) {
                std::cerr << sink.error() << '\n';
                code = gsb::ErrorCode::SinkFailure;
            }
        }
    } else {
        TextVectorSink sink(options.vectorsPath, &std::cout);
        if (!sink.good()) {
            std::cerr << sink.error() << '\n';
            return static_cast<int>(gsb::ErrorCode::SinkFailure);
        }
        code = gsb::solveTridiagonalStreaming(diagonal.data(), offDiagonal.data(), n,
                                               solveOptions, sink, &eigenvalues, &ranks);
        if (code == gsb::ErrorCode::Ok && !sink.good()) {
            std::cerr << sink.error() << '\n';
            code = gsb::ErrorCode::SinkFailure;
        }
    }

    const auto endTime = std::chrono::steady_clock::now();
    const double elapsedSeconds =
        std::chrono::duration<double>(endTime - startTime).count();

    if (code != gsb::ErrorCode::Ok) {
        std::cerr << "Solver failed: " << gsb::errorCodeName(code) << '\n';
        return static_cast<int>(code);
    }

    if (options.eigenvaluesPath != "-") {
        std::ofstream eigenvalueFile(options.eigenvaluesPath);
        if (!eigenvalueFile) {
            std::cerr << "Cannot open eigenvalue output: " << options.eigenvaluesPath << '\n';
            return static_cast<int>(gsb::ErrorCode::SinkFailure);
        }
        eigenvalueFile << std::setprecision(17);
        for (double eigenvalue : eigenvalues) eigenvalueFile << eigenvalue << '\n';
    } else {
        std::cerr << std::setprecision(17);
        for (double eigenvalue : eigenvalues) std::cerr << eigenvalue << '\n';
    }

    std::ostream& summaryStream =
        (options.vectorsPath == "-") ? std::cerr : std::cout;
    summaryStream << std::setprecision(6)
              << "{\"order\":" << n
              << ",\"returned\":" << eigenvalues.size()
              << ",\"seconds\":" << elapsedSeconds
              << ",\"peak_rss_mib\":" << peakResidentMemoryMiB()
              << ",\"eigenvalues\":\"" << options.eigenvaluesPath
              << "\",\"vectors\":\"" << options.vectorsPath << "\"}\n";
    return 0;
}
