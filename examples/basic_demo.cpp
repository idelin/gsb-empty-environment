#include "art/adaptive_radix_tree.h"

#include <cstdint>
#include <iostream>
#include <string>

int main() {
    art::AdaptiveRadixTree tree;

    tree.insert("user:1001:name", 1);
    tree.insert("user:1001:email", 2);
    tree.insert("user:1002:name", 3);
    tree.insert(std::string("binary\0key", 10), 4);

    std::uint64_t value = 0;
    if (tree.get("user:1001:email", value)) {
        std::cout << "email row id=" << value << '\n';
    }

    std::cout << "keys with prefix user:1001:\n";
    for (const art::Entry& entry : tree.prefix_scan("user:1001:")) {
        std::cout << "  " << entry.key << " -> " << entry.value << '\n';
    }

    std::cout << "ordered range [user:1001:, user:1002:)\n";
    for (const art::Entry& entry :
         tree.range_scan("user:1001:", "user:1002:")) {
        std::cout << "  " << entry.key << " -> " << entry.value << '\n';
    }

    tree.erase("user:1001:name");
    std::cout << "size after erase=" << tree.size() << '\n';
    return 0;
}
