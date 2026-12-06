#include "amf3/value.hpp"

#include <cmath>
#include <cstdio>
#include <iomanip>
#include <sstream>

namespace amf3 {

const char* typeName(Type type) noexcept {
    switch (type) {
        case Type::Undefined: return "Undefined";
        case Type::Null: return "Null";
        case Type::Boolean: return "Boolean";
        case Type::Integer: return "Integer";
        case Type::Double: return "Double";
        case Type::String: return "String";
        case Type::XmlDocument: return "XmlDocument";
        case Type::Xml: return "Xml";
        case Type::Date: return "Date";
        case Type::Array: return "Array";
        case Type::Object: return "Object";
        case Type::ByteArray: return "ByteArray";
        case Type::VectorInt: return "VectorInt";
        case Type::VectorUInt: return "VectorUInt";
        case Type::VectorDouble: return "VectorDouble";
        case Type::VectorObject: return "VectorObject";
        case Type::Dictionary: return "Dictionary";
    }
    return "Unknown";
}

namespace {

std::string escapeText(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (const unsigned char ch : text) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\0': out += "\\0"; break;
            default:
                if (ch < 0x20 || ch == 0x7F) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\x%02X", ch);
                    out += buffer;
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

std::string formatNumber(double value) {
    std::ostringstream stream;
    stream << std::setprecision(17) << value;
    return stream.str();
}

void indentLine(std::string& out, int depth) {
    out.append(static_cast<std::size_t>(depth) * 2, ' ');
}

void dumpInto(const Value& value, std::string& out, int depth);

void dumpPair(const std::string& key, const std::shared_ptr<Value>& child,
              std::string& out, int depth) {
    indentLine(out, depth);
    out += escapeText(key);
    out += " = ";
    if (child) {
        dumpInto(*child, out, depth + 1);
    } else {
        out += "<null shared>";
    }
    out.push_back('\n');
}

void dumpInto(const Value& value, std::string& out, int depth) {
    switch (value.type) {
        case Type::Undefined:
            out += "Undefined";
            return;
        case Type::Null:
            out += "Null";
            return;
        case Type::Boolean:
            out += value.boolean ? "Boolean(true)" : "Boolean(false)";
            return;
        case Type::Integer:
            out += "Integer(" + std::to_string(value.integer) + ")";
            return;
        case Type::Double:
            out += "Double(" + formatNumber(value.number) + ")";
            return;
        case Type::String:
            out += "String(" + escapeText(value.text) + ")";
            return;
        case Type::XmlDocument:
            out += "XmlDocument(" + escapeText(value.text) + ")";
            return;
        case Type::Xml:
            out += "Xml(" + escapeText(value.text) + ")";
            return;
        case Type::Date:
            out += "Date(" + formatNumber(value.number) + "ms)";
            return;
        case Type::ByteArray: {
            out += "ByteArray(" + std::to_string(value.bytes.size()) + " bytes)";
            return;
        }
        case Type::VectorInt:
            out += "VectorInt[" + std::to_string(value.vectorInt.size()) + "]";
            return;
        case Type::VectorUInt:
            out += "VectorUInt[" + std::to_string(value.vectorUInt.size()) + "]";
            return;
        case Type::VectorDouble:
            out += "VectorDouble[" + std::to_string(value.vectorDouble.size()) + "]";
            return;
        case Type::VectorObject:
            out += "VectorObject[" + std::to_string(value.vectorObject.size()) + "]\n";
            for (const auto& item : value.vectorObject) {
                indentLine(out, depth + 1);
                if (item) dumpInto(*item, out, depth + 1);
                out.push_back('\n');
            }
            return;
        case Type::Array: {
            out += "Array(assoc=" + std::to_string(value.associative.size()) +
                   ", dense=" + std::to_string(value.dense.size()) + ")\n";
            for (const auto& [key, child] : value.associative) {
                dumpPair(key, child, out, depth + 1);
            }
            for (std::size_t i = 0; i < value.dense.size(); ++i) {
                indentLine(out, depth + 1);
                out += "[" + std::to_string(i) + "] = ";
                if (value.dense[i]) dumpInto(*value.dense[i], out, depth + 1);
                out.push_back('\n');
            }
            return;
        }
        case Type::Object: {
            out += "Object(class=" + escapeText(value.className) +
                   (value.isDynamic ? ", dynamic" : "") +
                   (value.isExternalizable ? ", externalizable" : "") + ")\n";
            for (const auto& [key, child] : value.sealedMembers) {
                dumpPair(key, child, out, depth + 1);
            }
            for (const auto& [key, child] : value.dynamicMembers) {
                dumpPair(key, child, out, depth + 1);
            }
            return;
        }
        case Type::Dictionary: {
            out += "Dictionary(entries=" + std::to_string(value.dictionary.size()) +
                   (value.weakKeys ? ", weakKeys" : "") + ")\n";
            for (const auto& entry : value.dictionary) {
                indentLine(out, depth + 1);
                out += "key=";
                if (entry.key) dumpInto(*entry.key, out, depth + 2);
                out += " -> value=";
                if (entry.value) dumpInto(*entry.value, out, depth + 2);
                out.push_back('\n');
            }
            return;
        }
    }
    out += "Unknown";
}

bool scalarEqual(const Value& left, const Value& right) {
    if (left.type != right.type) return false;
    switch (left.type) {
        case Type::Undefined:
        case Type::Null:
            return true;
        case Type::Boolean:
            return left.boolean == right.boolean;
        case Type::Integer:
            return left.integer == right.integer;
        case Type::Double:
            if (std::isnan(left.number) && std::isnan(right.number)) return true;
            return left.number == right.number;
        case Type::String:
        case Type::XmlDocument:
        case Type::Xml:
            return left.text == right.text;
        case Type::Date:
            return left.number == right.number;
        case Type::ByteArray:
            return left.bytes == right.bytes;
        case Type::VectorInt:
            return left.vectorInt == right.vectorInt;
        case Type::VectorUInt:
            return left.vectorUInt == right.vectorUInt;
        case Type::VectorDouble:
            return left.vectorDouble == right.vectorDouble;
        default:
            return false;
    }
}

bool sharedEqual(const std::shared_ptr<Value>& left,
                 const std::shared_ptr<Value>& right) {
    if (left.get() == right.get()) return true;
    if (!left || !right) return false;
    return deepEquals(*left, *right);
}

}  // namespace

std::string dumpValue(const Value& value) {
    std::string out;
    dumpInto(value, out, 0);
    return out;
}

bool deepEquals(const Value& left, const Value& right) {
    if (left.type != right.type) return false;
    if (scalarEqual(left, right)) return true;

    switch (left.type) {
        case Type::Array: {
            if (left.associative.size() != right.associative.size() ||
                left.dense.size() != right.dense.size()) {
                return false;
            }
            for (std::size_t i = 0; i < left.associative.size(); ++i) {
                if (left.associative[i].first != right.associative[i].first) return false;
                if (!sharedEqual(left.associative[i].second, right.associative[i].second)) {
                    return false;
                }
            }
            for (std::size_t i = 0; i < left.dense.size(); ++i) {
                if (!sharedEqual(left.dense[i], right.dense[i])) return false;
            }
            return true;
        }
        case Type::Object: {
            if (left.className != right.className ||
                left.isDynamic != right.isDynamic ||
                left.isExternalizable != right.isExternalizable ||
                left.sealedMembers.size() != right.sealedMembers.size() ||
                left.dynamicMembers.size() != right.dynamicMembers.size()) {
                return false;
            }
            for (std::size_t i = 0; i < left.sealedMembers.size(); ++i) {
                if (left.sealedMembers[i].first != right.sealedMembers[i].first) return false;
                if (!sharedEqual(left.sealedMembers[i].second, right.sealedMembers[i].second)) {
                    return false;
                }
            }
            for (std::size_t i = 0; i < left.dynamicMembers.size(); ++i) {
                if (left.dynamicMembers[i].first != right.dynamicMembers[i].first) return false;
                if (!sharedEqual(left.dynamicMembers[i].second, right.dynamicMembers[i].second)) {
                    return false;
                }
            }
            return true;
        }
        case Type::VectorObject:
            if (left.vectorObject.size() != right.vectorObject.size()) return false;
            for (std::size_t i = 0; i < left.vectorObject.size(); ++i) {
                if (!sharedEqual(left.vectorObject[i], right.vectorObject[i])) return false;
            }
            return true;
        case Type::Dictionary:
            if (left.dictionary.size() != right.dictionary.size() ||
                left.weakKeys != right.weakKeys) {
                return false;
            }
            for (std::size_t i = 0; i < left.dictionary.size(); ++i) {
                if (!sharedEqual(left.dictionary[i].key, right.dictionary[i].key) ||
                    !sharedEqual(left.dictionary[i].value, right.dictionary[i].value)) {
                    return false;
                }
            }
            return true;
        default:
            return false;
    }
}

std::shared_ptr<Value> cloneTree(const Value& value) {
    auto copy = std::make_shared<Value>(value);  // Copies vectors of shared_ptr.
    // Deep-copy composite children so the clone owns an independent graph.
    auto cloneChildren = [](Value& node) {
        for (auto& [key, child] : node.associative) {
            if (child) child = cloneTree(*child);
        }
        for (auto& child : node.dense) {
            if (child) child = cloneTree(*child);
        }
        for (auto& [key, child] : node.sealedMembers) {
            if (child) child = cloneTree(*child);
        }
        for (auto& [key, child] : node.dynamicMembers) {
            if (child) child = cloneTree(*child);
        }
        for (auto& child : node.vectorObject) {
            if (child) child = cloneTree(*child);
        }
        for (auto& entry : node.dictionary) {
            if (entry.key) entry.key = cloneTree(*entry.key);
            if (entry.value) entry.value = cloneTree(*entry.value);
        }
    };
    cloneChildren(*copy);
    return copy;
}

}  // namespace amf3
