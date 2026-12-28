#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace dante::json {

class Value {
public:
    using Array = std::vector<Value>;
    using Object = std::map<std::string, Value>;
    using Storage = std::variant<std::nullptr_t, bool, double, std::string, Array, Object>;

    Value() : data_(nullptr) {}
    Value(std::nullptr_t) : data_(nullptr) {}
    Value(bool b) : data_(b) {}
    Value(int i) : data_(static_cast<double>(i)) {}
    Value(unsigned int u) : data_(static_cast<double>(u)) {}
    Value(int64_t i) : data_(static_cast<double>(i)) {}
    Value(uint64_t u) : data_(static_cast<double>(u)) {}
    Value(double d) : data_(d) {}
    Value(const char* s) : data_(std::string(s ? s : "")) {}
    Value(std::string s) : data_(std::move(s)) {}
    Value(std::string_view s) : data_(std::string(s)) {}
    Value(Array a) : data_(std::move(a)) {}
    Value(Object o) : data_(std::move(o)) {}

    static Value array() { return Value(Array{}); }
    static Value object() { return Value(Object{}); }

    bool is_null() const { return std::holds_alternative<std::nullptr_t>(data_); }
    bool is_bool() const { return std::holds_alternative<bool>(data_); }
    bool is_number() const { return std::holds_alternative<double>(data_); }
    bool is_string() const { return std::holds_alternative<std::string>(data_); }
    bool is_array() const { return std::holds_alternative<Array>(data_); }
    bool is_object() const { return std::holds_alternative<Object>(data_); }

    bool as_bool(bool fallback = false) const {
        return is_bool() ? std::get<bool>(data_) : fallback;
    }
    double as_double(double fallback = 0.0) const {
        return is_number() ? std::get<double>(data_) : fallback;
    }
    int64_t as_int(int64_t fallback = 0) const {
        return is_number() ? static_cast<int64_t>(std::get<double>(data_)) : fallback;
    }
    const std::string& as_string() const {
        static const std::string kEmpty;
        return is_string() ? std::get<std::string>(data_) : kEmpty;
    }
    std::string as_string_or(std::string_view fallback) const {
        return is_string() ? std::get<std::string>(data_) : std::string(fallback);
    }
    const Array& as_array() const {
        static const Array kEmpty;
        return is_array() ? std::get<Array>(data_) : kEmpty;
    }
    Array& as_array_mut() {
        if (!is_array()) data_ = Array{};
        return std::get<Array>(data_);
    }
    const Object& as_object() const {
        static const Object kEmpty;
        return is_object() ? std::get<Object>(data_) : kEmpty;
    }
    Object& as_object_mut() {
        if (!is_object()) data_ = Object{};
        return std::get<Object>(data_);
    }

    bool contains(const std::string& key) const {
        if (!is_object()) return false;
        const auto& obj = std::get<Object>(data_);
        return obj.find(key) != obj.end();
    }

    const Value* find(const std::string& key) const {
        if (!is_object()) return nullptr;
        const auto& obj = std::get<Object>(data_);
        auto it = obj.find(key);
        return it == obj.end() ? nullptr : &it->second;
    }

    Value& operator[](const std::string& key) {
        return as_object_mut()[key];
    }

    const Value& at_or_null(const std::string& key) const {
        static const Value kNull;
        const auto* p = find(key);
        return p ? *p : kNull;
    }

    void push_back(Value v) {
        as_array_mut().push_back(std::move(v));
    }

    std::string dump(bool pretty = false, int indent = 0) const;

private:
    Storage data_;
};

std::string escape_string(std::string_view s);

struct ParseResult {
    bool ok = false;
    Value value;
    std::string error;
};

ParseResult parse_builtin(std::string_view input);
ParseResult parse(std::string_view input);
std::string active_parser_backend();

} // namespace dante::json
