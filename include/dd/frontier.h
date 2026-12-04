#pragma once

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <stdexcept>
#include <vector>

#include "dd/timestamp.h"

namespace dd {

// An antichain of lower bounds on logical times that can still receive data.
// An empty frontier has no meaningful minimum and is treated as "not
// compactable".
class Frontier {
public:
    Frontier() = default;

    explicit Frontier(std::vector<Timestamp> elements) {
        for (const Timestamp& element : elements) {
            Insert(element);
        }
    }

    Frontier(std::initializer_list<Timestamp> elements) {
        for (const Timestamp& element : elements) {
            Insert(element);
        }
    }

    bool Empty() const noexcept { return elements_.empty(); }

    const std::vector<Timestamp>& Elements() const noexcept { return elements_; }

    // Insert while preserving the antichain property.
    void Insert(const Timestamp& time) {
        for (const Timestamp& existing : elements_) {
            if (PartialLessEqual(existing, time)) {
                return;
            }
        }
        elements_.erase(
            std::remove_if(elements_.begin(), elements_.end(),
                           [&time](const Timestamp& existing) {
                               return PartialLessEqual(time, existing);
                           }),
            elements_.end());
        elements_.push_back(time);
        std::sort(elements_.begin(), elements_.end());
    }

    bool Contains(const Timestamp& time) const noexcept {
        for (const Timestamp& element : elements_) {
            if (element == time) {
                return true;
            }
        }
        return false;
    }

    // True when some frontier element is <= time.  Queries at such times are
    // preserved by Trace::AdvanceFrontier.
    bool InAdvance(const Timestamp& time) const noexcept {
        for (const Timestamp& element : elements_) {
            if (PartialLessEqual(element, time)) {
                return true;
            }
        }
        return false;
    }

    // Component-wise greatest lower bound of the frontier elements.
    Timestamp Minimum() const {
        if (elements_.empty()) {
            throw std::logic_error("empty frontier has no minimum");
        }
        std::uint64_t epoch = elements_.front().epoch;
        std::uint64_t iter = elements_.front().iter;
        for (const Timestamp& element : elements_) {
            epoch = std::min(epoch, element.epoch);
            iter = std::min(iter, element.iter);
        }
        return Timestamp{epoch, iter};
    }

private:
    std::vector<Timestamp> elements_;
};

// The task terminology uses "AntChain"; the type is an antichain of times.
using AntChain = Frontier;

}  // namespace dd
