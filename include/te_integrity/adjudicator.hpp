#pragma once

#include "te_integrity/common.hpp"
#include "te_integrity/file_inspector.hpp"
#include "te_integrity/policy.hpp"
#include "te_integrity/tsd.hpp"

#include <string>
#include <string_view>

namespace te_integrity {

enum class AdjudicationOperation {
    Execute,
    LoadSharedLibrary,
    OpenScript
};

const char* to_string(AdjudicationOperation operation) noexcept;
PolicyFlag check_flag_for(AdjudicationOperation operation) noexcept;

struct Decision {
    bool allowed = false;
    ErrorCode code = ErrorCode::CheckFailed;
    std::string reason;
    std::string canonical_path;
};

class Adjudicator {
public:
    Adjudicator(const PolicyState& policy,
                const TsdDatabase& database,
                FileInspector inspector);

    Decision adjudicate(AdjudicationOperation operation,
                        std::string_view path) const;

private:
    const PolicyState& policy_;
    const TsdDatabase& database_;
    FileInspector inspector_;
};

}
