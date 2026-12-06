#include "hammer2_audit/hammer2_audit.hpp"

#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: hammer2-audit <hammer2-image>\n";
        return 2;
    }

    const h2audit::AuditResult result = h2audit::auditFile(argv[1]);
    std::cout << result.report();
    return result.clean ? 0 : 1;
}
