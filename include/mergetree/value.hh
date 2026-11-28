#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace mergetree {

// 标量列值：NULL / Int64 / Double / String。
class Value {
public:
    using Storage = std::variant<std::monostate, int64_t, double, std::string>;

    Value() = default;
    Value(int value) : storage_(static_cast<int64_t>(value)) {}
    Value(int64_t value) : storage_(value) {}
    Value(double value) : storage_(value) {}
    Value(const char* value) : storage_(std::string(value)) {}
    Value(std::string value) : storage_(std::move(value)) {}

    const Storage& storage() const noexcept { return storage_; }

    bool is_null() const noexcept {
        return std::holds_alternative<std::monostate>(storage_);
    }

    int64_t as_int64() const { return std::get<int64_t>(storage_); }
    double as_double() const { return std::get<double>(storage_); }
    const std::string& as_string() const {
        return std::get<std::string>(storage_);
    }

    friend bool operator==(const Value& lhs, const Value& rhs) {
        return compare(lhs, rhs) == 0;
    }

    // 全局全序比较：NULL < Int64 < Double < String；
    // Int64 与 Double 按数值大小比较，其余跨类型按类型序号排序。
    static int compare(const Value& lhs, const Value& rhs) {
        const Storage& a = lhs.storage_;
        const Storage& b = rhs.storage_;

        if (const auto* ai = std::get_if<int64_t>(&a)) {
            if (const auto* bi = std::get_if<int64_t>(&b)) {
                if (*ai < *bi) return -1;
                return *ai > *bi ? 1 : 0;
            }
            if (const auto* bd = std::get_if<double>(&b)) {
                return static_cast<double>(*ai) < *bd ? -1 : 1;
            }
            return -1;
        }
        if (const auto* ad = std::get_if<double>(&a)) {
            if (const auto* bi = std::get_if<int64_t>(&b)) {
                return *ad < static_cast<double>(*bi) ? -1 : 1;
            }
            if (const auto* bd = std::get_if<double>(&b)) {
                if (*ad < *bd) return -1;
                return *ad > *bd ? 1 : 0;
            }
            return -1;
        }
        if (const auto* as = std::get_if<std::string>(&a)) {
            if (const auto* bs = std::get_if<std::string>(&b)) {
                if (*as < *bs) return -1;
                return *as > *bs ? 1 : 0;
            }
            return 1;
        }
        // lhs 为 NULL：NULL 是最小类型。
        return std::holds_alternative<std::monostate>(b) ? 0 : -1;
    }

private:
    Storage storage_;
};

inline Value make_null() { return Value{}; }

using KeyTuple = std::vector<Value>;

// 排序键元组字典序比较；长度不同时按前缀规则（较短且为前缀则更小）。
inline int compare_key_tuple(const KeyTuple& lhs, const KeyTuple& rhs) {
    const size_t common = std::min(lhs.size(), rhs.size());
    for (size_t i = 0; i < common; ++i) {
        const int cmp = Value::compare(lhs[i], rhs[i]);
        if (cmp != 0) {
            return cmp;
        }
    }
    if (lhs.size() < rhs.size()) return -1;
    if (lhs.size() > rhs.size()) return 1;
    return 0;
}

// 字符串形式的等值/范围条件（谓词表达式的便捷构造）。
inline bool value_equals_string(const Value& value, std::string_view expected) {
    const auto* text = std::get_if<std::string>(&value.storage());
    return text != nullptr && *text == expected;
}

}  // namespace mergetree
