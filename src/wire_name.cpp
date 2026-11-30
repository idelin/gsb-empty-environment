#include "dnssec/wire_name.hpp"

#include <algorithm>

namespace dnssec {
namespace {

constexpr std::uint8_t kPointerMask = 0xC0U;

}  // namespace

std::uint8_t WireName::fold_lower(std::uint8_t ch) noexcept {
    if (ch >= 'A' && ch <= 'Z') {
        return static_cast<std::uint8_t>(ch + ('a' - 'A'));
    }
    return ch;
}

Result<WireName> WireName::parse(const std::vector<std::uint8_t>& data) {
    return parse(data.data(), data.size());
}

Result<WireName> WireName::parse(const std::uint8_t* data, std::size_t length) {
    if (data == nullptr || length == 0) {
        return Result<WireName>::failure(ErrorCode::kEmptyInput);
    }

    WireName name;
    std::size_t offset = 0;
    std::size_t total = 0;

    while (true) {
        if (offset >= length) {
            return Result<WireName>::failure(ErrorCode::kTruncatedInput);
        }

        const std::uint8_t length_octet = data[offset];
        if (length_octet == 0U) {
            // Terminating zero octet; the root itself is a valid name.
            return Result<WireName>::success(std::move(name));
        }

        // The two most significant bits select compression (11) or the
        // obsolete extended-label (01) forms, both of which are illegal here.
        const std::uint8_t label_type = static_cast<std::uint8_t>(length_octet & kPointerMask);
        if (label_type == kPointerMask) {
            return Result<WireName>::failure(ErrorCode::kCompressionPointerRejected);
        }
        if (label_type != 0U) {
            return Result<WireName>::failure(ErrorCode::kExtendedLabelRejected);
        }

        const std::size_t label_length = length_octet;  // Top two bits are zero.
        if (label_length > kMaxLabelLength) {
            return Result<WireName>::failure(ErrorCode::kLabelTooLong);
        }
        // Reject before reading: total includes this label's length octet,
        // its content, and the terminating zero octet that follows.
        if (total + label_length + 2 > kMaxNameWireLength) {
            return Result<WireName>::failure(ErrorCode::kNameTooLong);
        }

        offset += 1;
        if (offset + label_length > length) {
            return Result<WireName>::failure(ErrorCode::kTruncatedInput);
        }

        std::vector<std::uint8_t> label(label_length);
        for (std::size_t i = 0; i < label_length; ++i) {
            label[i] = fold_lower(data[offset + i]);
        }
        name.labels_.push_back(std::move(label));
        offset += label_length;

        total += label_length + 1;
        if (total + 1 > kMaxNameWireLength) {
            return Result<WireName>::failure(ErrorCode::kNameTooLong);
        }
    }
}

Result<WireName> WireName::from_dotted(const std::string& dotted) {
    WireName name;

    std::size_t start = 0;
    const std::size_t last = dotted.empty() ? 0 : dotted.size() - 1;
    const bool has_trailing_dot = !dotted.empty() && dotted[last] == '.';
    const std::size_t scan_end = has_trailing_dot ? last : dotted.size();

    while (start < scan_end) {
        std::size_t end = start;
        while (end < scan_end && dotted[end] != '.') {
            ++end;
        }
        const std::size_t label_length = end - start;
        if (label_length == 0) {
            return Result<WireName>::failure(ErrorCode::kInvalidLabelType);
        }
        if (label_length > kMaxLabelLength) {
            return Result<WireName>::failure(ErrorCode::kLabelTooLong);
        }

        std::vector<std::uint8_t> label(label_length);
        for (std::size_t i = 0; i < label_length; ++i) {
            label[i] = fold_lower(static_cast<std::uint8_t>(dotted[start + i]));
        }
        name.labels_.push_back(std::move(label));

        start = end + 1;
    }

    if (name.wire_length() > kMaxNameWireLength) {
        return Result<WireName>::failure(ErrorCode::kNameTooLong);
    }
    return Result<WireName>::success(std::move(name));
}

std::vector<std::uint8_t> WireName::to_wire() const {
    std::vector<std::uint8_t> wire;
    wire.reserve(wire_length());
    for (const auto& label : labels_) {
        wire.push_back(static_cast<std::uint8_t>(label.size()));
        wire.insert(wire.end(), label.begin(), label.end());
    }
    wire.push_back(0U);
    return wire;
}

std::string WireName::to_dotted() const {
    if (labels_.empty()) {
        return ".";
    }
    std::string output;
    for (const auto& label : labels_) {
        output.append(reinterpret_cast<const char*>(label.data()), label.size());
        output.push_back('.');
    }
    return output;
}

std::size_t WireName::wire_length() const noexcept {
    std::size_t total = 1;  // Terminating zero octet.
    for (const auto& label : labels_) {
        total += label.size() + 1;
    }
    return total;
}

bool WireName::equals(const WireName& other) const noexcept {
    return labels_ == other.labels_;
}

WireName WireName::parent() const {
    WireName result;
    if (labels_.size() <= 1) {
        return result;  // Parent of a top-level label (or root) is the root.
    }
    result.labels_.assign(labels_.begin() + 1, labels_.end());
    return result;
}

WireName WireName::wildcard_child() const {
    WireName result;
    result.labels_.reserve(labels_.size() + 1);
    result.labels_.push_back({static_cast<std::uint8_t>('*')});
    result.labels_.insert(result.labels_.end(), labels_.begin(), labels_.end());
    return result;
}

}  // namespace dnssec
