#pragma once

#include <map>
#include <utility>

#include "dd/diff.h"
#include "dd/timestamp.h"

namespace dd {

template <class Key, class Value>
struct Update {
    Key key;
    Value value;
    Timestamp time;
    Diff diff;
};

// A Z-set with a fixed key/value schema.  The integer is the multiplicity.
template <class Key, class Value>
using ZSet = std::map<std::pair<Key, Value>, Diff>;

}  // namespace dd
