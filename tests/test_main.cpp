#include "test_framework.hpp"

int main() {
    return gsb_test::TestRegistry::instance().execute();
}
