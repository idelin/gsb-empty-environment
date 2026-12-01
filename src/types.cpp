#include "ddp_comm/types.hpp"

namespace ddp {

const char* reduceOpName(ReduceOp op) {
    switch (op) {
        case ReduceOp::Sum:
            return "SUM";
        case ReduceOp::Max:
            return "MAX";
        case ReduceOp::Min:
            return "MIN";
        case ReduceOp::Avg:
            return "AVG";
    }
    return "UNKNOWN";
}

ReduceOp parseReduceOp(const std::string& name) {
    if (name == "SUM" || name == "sum") {
        return ReduceOp::Sum;
    }
    if (name == "MAX" || name == "max") {
        return ReduceOp::Max;
    }
    if (name == "MIN" || name == "min") {
        return ReduceOp::Min;
    }
    if (name == "AVG" || name == "avg") {
        return ReduceOp::Avg;
    }
    throw DdpError("unknown reduction operator: " + name);
}

}  // namespace ddp
