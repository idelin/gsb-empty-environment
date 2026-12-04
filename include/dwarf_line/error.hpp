#pragma once

#include <stdexcept>
#include <string>

namespace dwarf_line {

class DwarfLineError : public std::runtime_error {
public:
    explicit DwarfLineError(const std::string& message)
        : std::runtime_error(message) {}

    explicit DwarfLineError(const char* message)
        : std::runtime_error(message) {}
};

}  // namespace dwarf_line
