#pragma once

#include <stdexcept>
#include <string>

namespace cowbtree {

class CowBTreeError : public std::runtime_error {
public:
    explicit CowBTreeError(const std::string& message) : std::runtime_error(message) {}
};

class PagePoolExhausted : public CowBTreeError {
public:
    explicit PagePoolExhausted(const std::string& message) : CowBTreeError(message) {}
};

class PageFormatError : public CowBTreeError {
public:
    explicit PageFormatError(const std::string& message) : CowBTreeError(message) {}
};

class RefcountError : public CowBTreeError {
public:
    explicit RefcountError(const std::string& message) : CowBTreeError(message) {}
};

}  // namespace cowbtree
