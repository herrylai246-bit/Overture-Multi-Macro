#include "Json.hpp"

#include <cmath>
#include <cstdio>
#include <sstream>

namespace json {
namespace {

// Encodes a Unicode code point as UTF-8. Roblox display names and Discord
// content are UTF-8 end to end, so \uXXXX escapes are decoded to UTF-8 here.
void appendUtf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out += static_cast<char>(cp);
    } else if (cp <= 0x7FF) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp <= 0xFFFF) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

struct Parser {
    const std::string& s;
    size_t i = 0;

    explicit Parser(const std::string& text) : s(text) {}

    void skipWs() {
        while (i < s.size() &&
               (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) {
            ++i;
        }
    }

    bool parseHex4(uint32_t& out) {
        if (i + 4 > s.size()) return false;
        out = 0;
        for (int k = 0; k < 4; ++k) {
            char c = s[i + k];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') out |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= static_cast<uint32_t>(c - 'A' + 10);
            else return false;
        }
        i += 4;
        return true;
    }

    bool parseString(std::string& out) {
        if (i >= s.size() || s[i] != '"') return false;
        ++i;
        out.clear();
        while (i < s.size()) {
            char c = s[i];
            if (c == '"') {
                ++i;
                return true;
            }
            if (c == '\\') {
                ++i;
                if (i >= s.size()) return false;
                char e = s[i++];
                switch (e) {
                    case '"': out += '"'; break;
                    case '\\': out += '\\'; break;
                    case '/': out += '/'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 't': out += '\t'; break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!parseHex4(cp)) return false;
                        // Combine UTF-16 surrogate pairs into one code point.
                        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < s.size() &&
                            s[i] == '\\' && s[i + 1] == 'u') {
                            size_t save = i;
                            i += 2;
                            uint32_t lo = 0;
                            if (parseHex4(lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            } else {
                                i = save;
                            }
                        }
                        appendUtf8(out, cp);
                        break;
                    }
                    default: return false;
                }
                continue;
            }
            out += c;
            ++i;
        }
        return false;
    }

    bool parseValue(Value& out) {
        skipWs();
        if (i >= s.size()) return false;
        char c = s[i];
        if (c == '{') return parseObject(out);
        if (c == '[') return parseArray(out);
        if (c == '"') {
            std::string str;
            if (!parseString(str)) return false;
            out = Value(std::move(str));
            return true;
        }
        if (s.compare(i, 4, "true") == 0) {
            i += 4;
            out = Value(true);
            return true;
        }
        if (s.compare(i, 5, "false") == 0) {
            i += 5;
            out = Value(false);
            return true;
        }
        if (s.compare(i, 4, "null") == 0) {
            i += 4;
            out = Value(nullptr);
            return true;
        }
        return parseNumber(out);
    }

    bool parseNumber(Value& out) {
        size_t start = i;
        if (i < s.size() && (s[i] == '-' || s[i] == '+')) ++i;
        bool digits = false;
        while (i < s.size() && ((s[i] >= '0' && s[i] <= '9') || s[i] == '.' ||
                                s[i] == 'e' || s[i] == 'E' ||
                                ((s[i] == '-' || s[i] == '+') &&
                                 (s[i - 1] == 'e' || s[i - 1] == 'E')))) {
            if (s[i] >= '0' && s[i] <= '9') digits = true;
            ++i;
        }
        if (!digits) return false;
        try {
            out = Value(std::stod(s.substr(start, i - start)));
        } catch (...) {
            return false;
        }
        return true;
    }

    bool parseArray(Value& out) {
        if (s[i] != '[') return false;
        ++i;
        Array arr;
        skipWs();
        if (i < s.size() && s[i] == ']') {
            ++i;
            out = Value(std::move(arr));
            return true;
        }
        while (i < s.size()) {
            Value v;
            if (!parseValue(v)) return false;
            arr.push_back(std::move(v));
            skipWs();
            if (i >= s.size()) return false;
            if (s[i] == ',') {
                ++i;
                continue;
            }
            if (s[i] == ']') {
                ++i;
                out = Value(std::move(arr));
                return true;
            }
            return false;
        }
        return false;
    }

    bool parseObject(Value& out) {
        if (s[i] != '{') return false;
        ++i;
        Object obj;
        skipWs();
        if (i < s.size() && s[i] == '}') {
            ++i;
            out = Value(std::move(obj));
            return true;
        }
        while (i < s.size()) {
            skipWs();
            std::string key;
            if (!parseString(key)) return false;
            skipWs();
            if (i >= s.size() || s[i] != ':') return false;
            ++i;
            Value v;
            if (!parseValue(v)) return false;
            obj[key] = std::move(v);
            skipWs();
            if (i >= s.size()) return false;
            if (s[i] == ',') {
                ++i;
                continue;
            }
            if (s[i] == '}') {
                ++i;
                out = Value(std::move(obj));
                return true;
            }
            return false;
        }
        return false;
    }
};

} // namespace

bool parse(const std::string& text, Value& out) {
    Parser p(text);
    Value v;
    if (!p.parseValue(v)) return false;
    out = std::move(v);
    return true;
}

std::string escape(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    // Pass UTF-8 bytes through unchanged; Discord and Roblox
                    // both accept raw UTF-8 in JSON bodies.
                    out += static_cast<char>(c);
                }
        }
    }
    out += "\"";
    return out;
}

std::string Value::dump() const {
    switch (type_) {
        case Type::Null: return "null";
        case Type::Bool: return bool_ ? "true" : "false";
        case Type::Number: {
            // Emit integral values without a trailing ".0" so Discord colors
            // and IDs serialize as plain integers.
            if (std::isfinite(num_) && std::fabs(num_) < 9.2e18 &&
                num_ == static_cast<double>(static_cast<long long>(num_))) {
                return std::to_string(static_cast<long long>(num_));
            }
            std::ostringstream os;
            os << num_;
            return os.str();
        }
        case Type::String: return escape(str_);
        case Type::Array: {
            std::string out = "[";
            bool first = true;
            for (const auto& v : arr_) {
                if (!first) out += ",";
                first = false;
                out += v.dump();
            }
            return out + "]";
        }
        case Type::Object: {
            std::string out = "{";
            bool first = true;
            for (const auto& kv : obj_) {
                if (!first) out += ",";
                first = false;
                out += escape(kv.first) + ":" + kv.second.dump();
            }
            return out + "}";
        }
    }
    return "null";
}

} // namespace json
