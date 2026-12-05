#include <cstdio>

#include "minitest.hpp"

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    return mt::runAll();
}
