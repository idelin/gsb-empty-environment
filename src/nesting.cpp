#include "cnested/nesting.h"

#include "cnested/solver.h"

namespace cnested {

const char* status_message(Status s) noexcept {
    switch (s) {
        case Status::Ok: return "ok";
        case Status::InvalidArgument: return "invalid argument";
        case Status::SelfIntersectingOrInvalidLoop:
            return "self-intersecting or invalid loop";
        case Status::InvalidHoleTopology:
            return "invalid hole topology";
        case Status::DoesNotFitStripWidth:
            return "part does not fit strip width";
        case Status::NoAllowedRotation:
            return "part has no allowed rotation";
        case Status::NumericFailure: return "numeric failure";
    }
    return "unknown";
}

NestingResult nest(const NestingInput& input) {
    NestingResult result;
    detail::NestingSolver solver(input);
    Status st = solver.validate();
    if (st != Status::Ok) {
        result.status = st;
        return result;
    }
    result = solver.run();
    if (!std::isfinite(result.length)) {
        // Width validated individually; a packing failure is reported as a
        // numeric/packing failure rather than silently producing garbage.
        result.status = Status::NumericFailure;
        result.length = 0;
        result.placements.clear();
        result.utilization = 0;
    }
    return result;
}

}  // namespace cnested
