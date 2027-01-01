#pragma once
//
// Minimal self-contained JSON parser/serializer.
//
// Deliberately dependency-free so the whole macro builds with nothing but a
// C++17 compiler and the Win32 SDK that ships with Windows. Only supports what
// this project actually needs:
//   - parsing Roblox's [BloxstrapRPC] payloads and Roblox Web API responses
//     (including \uXXXX escapes, since Roblox display names are often non-ASCII)
//   - building Discord webhook payloads
//
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace json {

class Value;
using Object = std::map<std::string, Value>;
using Array = std::vector<Value>;

enum class Type { Null, Bool, Number, String, Array, Object };

class Value {
public:
    Value() : type_(Type::Null) {}
    Value(std::nullptr_t) : type_(Type::Null) {}
    Value(bool b) : type_(Type::Bool), bool_(b) {}
    Value(double n) : type_(Type::Number), num_(n) {}
    Value(int n) : type_(Type::Number), num_(static_cast<double>(n)) {}
    Value(long long n) : type_(Type::Number), num_(static_cast<double>(n)) {}
    Value(const char* s) : type_(Type::String), str_(s ? s : "") {}
    Value(std::string s) : type_(Type::String), str_(std::move(s)) {}
    Value(Array a) : type_(Type::Array), arr_(std::move(a)) {}
    Value(Object o) : type_(Type::Object), obj_(std::move(o)) {}

    Type type() const { return type_; }
    bool is_null() const { return type_ == Type::Null; }
    bool is_object() const { return type_ == Type::Object; }
    bool is_array() const { return type_ == Type::Array; }
    bool is_string() const { return type_ == Type::String; }
    bool is_number() const { return type_ == Type::Number; }

    // Safe accessors: return a default rather than throwing, because every
    // caller here is parsing untrusted remote data whose shape may change.
    std::string as_string(const std::string& def = "") const {
        return type_ == Type::String ? str_ : def;
    }
    double as_number(double def = 0.0) const {
        return type_ == Type::Number ? num_ : def;
    }
    long long as_int(long long def = 0) const {
        return type_ == Type::Number ? static_cast<long long>(num_) : def;
    }
    bool as_bool(bool def = false) const {
        return type_ == Type::Bool ? bool_ : def;
    }

    // Object lookup; returns a null Value when absent or not an object, so
    // chained lookups like v["data"]["largeImage"]["hoverText"] stay safe.
    const Value& operator[](const std::string& key) const {
        static const Value kNull;
        if (type_ != Type::Object) return kNull;
        auto it = obj_.find(key);
        return it == obj_.end() ? kNull : it->second;
    }
    const Value& operator[](size_t i) const {
        static const Value kNull;
        if (type_ != Type::Array || i >= arr_.size()) return kNull;
        return arr_[i];
    }
    size_t size() const {
        if (type_ == Type::Array) return arr_.size();
        if (type_ == Type::Object) return obj_.size();
        return 0;
    }
    const Array& items() const {
        static const Array kEmpty;
        return type_ == Type::Array ? arr_ : kEmpty;
    }
    const Object& fields() const {
        static const Object kEmpty;
        return type_ == Type::Object ? obj_ : kEmpty;
    }

    // Mutating helpers used when building outbound payloads.
    void set(const std::string& key, Value v) {
        type_ = Type::Object;
        obj_[key] = std::move(v);
    }
    void push_back(Value v) {
        type_ = Type::Array;
        arr_.push_back(std::move(v));
    }

    std::string dump() const;

private:
    Type type_;
    bool bool_ = false;
    double num_ = 0.0;
    std::string str_;
    Array arr_;
    Object obj_;
};

// Parses `text`. Returns false on malformed input (callers treat that as
// "ignore this line/response" rather than an error worth surfacing).
bool parse(const std::string& text, Value& out);

// Escapes a string as a JSON string literal (including surrounding quotes).
std::string escape(const std::string& s);

} // namespace json
