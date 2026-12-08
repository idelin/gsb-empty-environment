#include "bpe/bpe.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void printUsage(std::ostream& out) {
    out <<
        "bpe - byte-level ordered-merge BPE encoder (C++17, standard library)\n"
        "\n"
        "Usage:\n"
        "  bpe encode -v <vocab> -i <input> [-o <output>] [-f <format>]\n"
        "  bpe <vocab> <input> [output]\n"
        "  bpe vocab-info -v <vocab>\n"
        "  bpe version\n"
        "\n"
        "Formats (default: tsv):\n"
        "  tsv   one token per line: <id>\\t<start-byte>\\t<end-byte>\n"
        "  ids   one token id per line\n"
        "  json  {\"tokens\":[[id,start,end],...]}\n"
        "  bin   little-endian records: int32 id, uint32 start, uint32 end\n"
        "\n"
        "Use '-' for <input>/<output> to read stdin / write stdout.\n";
}

std::vector<uint8_t> readFileOrStdin(const std::string& path) {
    if (path == "-") {
        std::vector<uint8_t> data((std::istreambuf_iterator<char>(std::cin)),
                                  std::istreambuf_iterator<char>());
        return data;
    }
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("cannot open input file: " + path);
    }
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
}

void writeLE32(std::ostream& out, uint32_t value) {
    char buffer[4];
    buffer[0] = static_cast<char>(value & 0xFFu);
    buffer[1] = static_cast<char>((value >> 8) & 0xFFu);
    buffer[2] = static_cast<char>((value >> 16) & 0xFFu);
    buffer[3] = static_cast<char>((value >> 24) & 0xFFu);
    out.write(buffer, 4);
}

int writeOutput(const std::string& outputPath, const std::string& format,
                const std::vector<bpe::Token>& tokens) {
    std::ofstream file;
    std::ostream* out = &std::cout;
    if (!outputPath.empty() && outputPath != "-") {
        file.open(outputPath, std::ios::binary | std::ios::trunc);
        if (!file) {
            std::cerr << "bpe: cannot open output file: " << outputPath << "\n";
            return 2;
        }
        out = &file;
    }

    if (format == "tsv") {
        for (const bpe::Token& token : tokens) {
            *out << token.id << '\t' << token.start << '\t' << token.end
                 << '\n';
        }
    } else if (format == "ids") {
        for (const bpe::Token& token : tokens) {
            *out << token.id << '\n';
        }
    } else if (format == "json") {
        *out << "{\"version\":\"" << bpe::version()
             << "\",\"token_count\":" << tokens.size()
             << ",\"tokens\":[";
        for (size_t i = 0; i < tokens.size(); ++i) {
            if (i != 0) *out << ',';
            const bpe::Token& token = tokens[i];
            *out << '[' << token.id << ',' << token.start << ',' << token.end
                 << ']';
        }
        *out << "]}\n";
    } else if (format == "bin") {
        for (const bpe::Token& token : tokens) {
            writeLE32(*out, token.id);
            writeLE32(*out, token.start);
            writeLE32(*out, token.end);
        }
    } else {
        std::cerr << "bpe: unknown format '" << format
                  << "': expected tsv, ids, json or bin\n";
        return 1;
    }

    if (file.is_open() && !file.good()) {
        std::cerr << "bpe: write failed for " << outputPath << "\n";
        return 2;
    }
    return 0;
}

std::string optionValue(int argc, char** argv, int& index,
                        const std::string& name) {
    if (index + 1 >= argc) {
        throw std::runtime_error("missing value for " + name);
    }
    return std::string(argv[++index]);
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc >= 2 && (std::strcmp(argv[1], "version") == 0 ||
                          std::strcmp(argv[1], "--version") == 0 ||
                          std::strcmp(argv[1], "-V") == 0)) {
            std::cout << "bpe " << bpe::version() << "\n";
            return 0;
        }
        if (argc >= 2 &&
            (std::strcmp(argv[1], "--help") == 0 ||
             std::strcmp(argv[1], "-h") == 0 ||
             std::strcmp(argv[1], "help") == 0)) {
            printUsage(std::cout);
            return 0;
        }

        std::string vocabPath;
        std::string inputPath;
        std::string outputPath;
        std::string format = "tsv";
        std::string command = "encode";

        int positional = 0;
        for (int i = 1; i < argc; ++i) {
            std::string arg = argv[i];
            if (arg == "encode" || arg == "tokenize" || arg == "tokenise") {
                command = "encode";
            } else if (arg == "vocab-info") {
                command = "vocab-info";
            } else if (arg == "-v" || arg == "--vocab") {
                vocabPath = optionValue(argc, argv, i, arg);
            } else if (arg == "--vocab-file" || arg == "--vocab_path" ||
                       arg == "--vocab.txt") {
                vocabPath = optionValue(argc, argv, i, arg);
            } else if (arg.rfind("--vocab=", 0) == 0) {
                vocabPath = arg.substr(std::strlen("--vocab="));
            } else if (arg.rfind("--vocab-file=", 0) == 0) {
                vocabPath = arg.substr(std::strlen("--vocab-file="));
            } else if (arg.rfind("--vocab_path=", 0) == 0) {
                vocabPath = arg.substr(std::strlen("--vocab_path="));
            } else if (arg == "-i" || arg == "--input") {
                inputPath = optionValue(argc, argv, i, arg);
            } else if (arg == "--input-file" || arg == "--input_path") {
                inputPath = optionValue(argc, argv, i, arg);
            } else if (arg.rfind("--input=", 0) == 0) {
                inputPath = arg.substr(std::strlen("--input="));
            } else if (arg.rfind("--input-file=", 0) == 0) {
                inputPath = arg.substr(std::strlen("--input-file="));
            } else if (arg.rfind("--input_path=", 0) == 0) {
                inputPath = arg.substr(std::strlen("--input_path="));
            } else if (arg == "-o" || arg == "--output") {
                outputPath = optionValue(argc, argv, i, arg);
            } else if (arg == "--output-file" || arg == "--output_path") {
                outputPath = optionValue(argc, argv, i, arg);
            } else if (arg.rfind("--output=", 0) == 0) {
                outputPath = arg.substr(std::strlen("--output="));
            } else if (arg.rfind("--output-file=", 0) == 0) {
                outputPath = arg.substr(std::strlen("--output-file="));
            } else if (arg.rfind("--output_path=", 0) == 0) {
                outputPath = arg.substr(std::strlen("--output_path="));
            } else if (arg == "-f" || arg == "--format") {
                format = optionValue(argc, argv, i, arg);
            } else if (arg.rfind("--format=", 0) == 0) {
                format = arg.substr(std::strlen("--format="));
            } else if (!arg.empty() && arg[0] == '-') {
                std::cerr << "bpe: unknown option '" << arg << "'\n\n";
                printUsage(std::cerr);
                return 1;
            } else {
                // Positional shorthand: bpe <vocab> <input> [output]
                if (positional == 0) vocabPath = arg;
                else if (positional == 1) inputPath = arg;
                else if (positional == 2) outputPath = arg;
                else {
                    std::cerr << "bpe: unexpected extra argument '" << arg
                              << "'\n";
                    return 1;
                }
                ++positional;
            }
        }

        if (command == "vocab-info") {
            if (vocabPath.empty()) {
                std::cerr << "bpe: vocab-info requires -v <vocab>\n";
                return 1;
            }
            bpe::Vocab vocab = bpe::Vocab::loadMergeFile(vocabPath);
            std::cout << "vocab: " << vocab.source() << "\n"
                      << "merge_rules: " << vocab.ruleCount() << "\n"
                      << "version: " << bpe::version() << "\n";
            return 0;
        }

        if (vocabPath.empty() || inputPath.empty()) {
            printUsage(std::cerr);
            return 1;
        }

        bpe::Vocab vocab = bpe::Vocab::loadMergeFile(vocabPath);
        std::vector<uint8_t> data = readFileOrStdin(inputPath);

        bpe::Encoder encoder(vocab);
        bpe::Scratch scratch;
        std::vector<bpe::Token> tokens;
        encoder.encodeInto(data.data(), data.size(), tokens, scratch);

        return writeOutput(outputPath, format, tokens);
    } catch (const std::exception& e) {
        std::cerr << "bpe: " << e.what() << "\n";
        return 2;
    }
}
