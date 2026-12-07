#include "sqlite_guard/sqlite_guard.hpp"

#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: sqlite_guard_scan <sqlite-file>\n";
        return 64;
    }

    sqlite_guard::ScanOptions options;
    const sqlite_guard::Report report = sqlite_guard::scan_file(argv[1], options);
    std::cout << report.summary() << '\n';
    std::cout << "page_size=" << report.header.page_size
              << " usable=" << report.header.usable_size
              << " declared_pages=" << report.header.declared_page_count
              << " roots=";
    for (std::size_t i = 0; i < report.schema_roots.size(); ++i) {
        if (i) std::cout << ',';
        std::cout << report.schema_roots[i];
    }
    std::cout << '\n';

    for (const sqlite_guard::Issue& issue : report.issues) {
        std::cout << issue.code_name << " page=" << issue.page
                  << " offset=" << issue.offset
                  << " detail=" << issue.detail << ' ' << issue.message << '\n';
    }
    return report.safe ? 0 : 2;
}
