#include "internal.hpp"

namespace msixaudit {
namespace detail {

namespace {

int hex_value(char character) {
    if (character >= '0' && character <= '9') {
        return character - '0';
    }
    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }
    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }
    return -1;
}

}  // namespace

bool percent_decode(const std::string& input, std::string& output) {
    output.clear();
    output.reserve(input.size());
    for (std::size_t index = 0; index < input.size(); ++index) {
        if (input[index] != '%') {
            output.push_back(input[index]);
            continue;
        }
        if (index + 2U >= input.size()) {
            return false;
        }
        const int high = hex_value(input[index + 1U]);
        const int low = hex_value(input[index + 2U]);
        if (high < 0 || low < 0) {
            return false;
        }
        output.push_back(
            static_cast<char>(static_cast<unsigned>(high) * 16U +
                              static_cast<unsigned>(low)));
        index += 2U;
    }
    return true;
}

}  // namespace detail
}  // namespace msixaudit
