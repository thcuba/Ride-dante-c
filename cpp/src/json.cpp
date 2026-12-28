#include "dante/activator_modules.hpp"
#include "dante/json.hpp"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <sstream>

namespace dante::json {

std::string escape_string(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 4);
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
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

static void write_indent(std::string& out, int level) {
    out.append(static_cast<size_t>(level) * 2, ' ');
}

static void dump_value(const Value& v, std::string& out, bool pretty, int indent) {
    if (v.is_null()) {
        out += "null";
    } else if (v.is_bool()) {
        out += v.as_bool() ? "true" : "false";
    } else if (v.is_number()) {
        double d = v.as_double();
        if (!std::isfinite(d)) {
            out += "null";
        } else {
            double int_part = 0.0;
            if (std::modf(d, &int_part) == 0.0 && d >= -9007199254740991.0 && d <= 9007199254740991.0) {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "%.0f", d == 0.0 ? 0.0 : d);
                out += buf;
            } else {
                std::ostringstream oss;
                oss << std::setprecision(12) << d;
                out += oss.str();
            }
        }
    } else if (v.is_string()) {
        out.push_back('"');
        out += escape_string(v.as_string());
        out.push_back('"');
    } else if (v.is_array()) {
        const auto& arr = v.as_array();
        if (arr.empty()) {
            out += "[]";
            return;
        }
        out.push_back('[');
        if (pretty) out.push_back('\n');
        for (size_t i = 0; i < arr.size(); ++i) {
            if (pretty) write_indent(out, indent + 1);
            dump_value(arr[i], out, pretty, indent + 1);
            if (i + 1 < arr.size()) out.push_back(',');
            if (pretty) out.push_back('\n');
        }
        if (pretty) write_indent(out, indent);
        out.push_back(']');
    } else if (v.is_object()) {
        const auto& obj = v.as_object();
        if (obj.empty()) {
            out += "{}";
            return;
        }
        out.push_back('{');
        if (pretty) out.push_back('\n');
        size_t idx = 0;
        for (const auto& [k, val] : obj) {
            if (pretty) write_indent(out, indent + 1);
            out.push_back('"');
            out += escape_string(k);
            out += pretty ? "\": " : "\":";
            dump_value(val, out, pretty, indent + 1);
            if (++idx < obj.size()) out.push_back(',');
            if (pretty) out.push_back('\n');
        }
        if (pretty) write_indent(out, indent);
        out.push_back('}');
    }
}

std::string Value::dump(bool pretty, int indent) const {
    std::string out;
    dump_value(*this, out, pretty, indent);
    return out;
}

namespace {

class Parser {
public:
    explicit Parser(std::string_view input) : s_(input) {}

    ParseResult run() {
        skip_ws();
        if (pos_ >= s_.size()) {
            return {false, nullptr, "Input JSON vuoto"};
        }
        Value val;
        if (!parse_value(val, 0)) {
            return {false, nullptr, err_};
        }
        skip_ws();
        if (pos_ != s_.size()) {
            return {false, nullptr, "Caratteri inattesi dopo il valore JSON"};
        }
        return {true, std::move(val), ""};
    }

private:
    static constexpr int kMaxDepth = 64;

    void skip_ws() {
        while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
            ++pos_;
        }
    }

    bool fail(const std::string& msg) {
        if (err_.empty()) err_ = msg;
        return false;
    }

    bool parse_value(Value& out, int depth) {
        if (depth > kMaxDepth) return fail("Annidamento JSON eccessivo");
        skip_ws();
        if (pos_ >= s_.size()) return fail("Fine inattesa dell'input JSON");
        char c = s_[pos_];
        if (c == '{') return parse_object(out, depth + 1);
        if (c == '[') return parse_array(out, depth + 1);
        if (c == '"') {
            std::string str;
            if (!parse_string(str)) return false;
            out = std::move(str);
            return true;
        }
        if (c == 't') return parse_literal("true", Value(true), out);
        if (c == 'f') return parse_literal("false", Value(false), out);
        if (c == 'n') return parse_literal("null", Value(nullptr), out);
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) return parse_number(out);
        return fail("Token JSON non valido");
    }

    bool parse_literal(std::string_view lit, Value val, Value& out) {
        if (s_.substr(pos_, lit.size()) != lit) return fail("Valore letterale JSON non valido");
        pos_ += lit.size();
        out = std::move(val);
        return true;
    }

    static bool parse_hex4(std::string_view s, size_t pos, uint32_t& out) {
        if (pos + 4 > s.size()) return false;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s[pos + i];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(10 + (c - 'a'));
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(10 + (c - 'A'));
            else return false;
        }
        out = v;
        return true;
    }

    static void append_utf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7f) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7ff) {
            out.push_back(static_cast<char>(0xc0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
        } else if (cp <= 0xffff) {
            out.push_back(static_cast<char>(0xe0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
        } else if (cp <= 0x10ffff) {
            out.push_back(static_cast<char>(0xf0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
        }
    }

    bool parse_string(std::string& out) {
        if (pos_ >= s_.size() || s_[pos_] != '"') return fail("Previste virgolette");
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            char c = s_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= s_.size()) return fail("Sequenza di escape incompleta");
                char e = s_[pos_++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!parse_hex4(s_, pos_, cp)) return fail("Escape unicode non valido");
                        pos_ += 4;
                        if (cp >= 0xd800 && cp <= 0xdbff && pos_ + 6 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                            uint32_t low = 0;
                            if (parse_hex4(s_, pos_ + 2, low) && low >= 0xdc00 && low <= 0xdfff) {
                                pos_ += 6;
                                cp = 0x10000 + (((cp - 0xd800) << 10) | (low - 0xdc00));
                            }
                        }
                        append_utf8(out, cp);
                        break;
                    }
                    default:
                        return fail("Escape JSON non valido");
                }
            } else if (static_cast<unsigned char>(c) < 0x20) {
                return fail("Carattere di controllo non valido in stringa JSON");
            } else {
                out.push_back(c);
            }
        }
        return fail("Stringa JSON non chiusa");
    }

    bool parse_number(Value& out) {
        size_t start = pos_;
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
            return fail("Numero JSON non valido");
        }
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                return fail("Parte decimale JSON non valida");
            }
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                return fail("Esponente JSON non valido");
            }
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        std::string token(s_.substr(start, pos_ - start));
        char* endp = nullptr;
        double val = std::strtod(token.c_str(), &endp);
        if (!endp || *endp != '\0' || !std::isfinite(val)) {
            return fail("Conversione numero JSON fallita");
        }
        out = val;
        return true;
    }

    bool parse_array(Value& out, int depth) {
        ++pos_; // skip [
        Value::Array arr;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            out = std::move(arr);
            return true;
        }
        while (true) {
            Value elem;
            if (!parse_value(elem, depth)) return false;
            arr.push_back(std::move(elem));
            skip_ws();
            if (pos_ >= s_.size()) return fail("Array JSON non chiuso");
            if (s_[pos_] == ']') {
                ++pos_;
                out = std::move(arr);
                return true;
            }
            if (s_[pos_] != ',') return fail("Prevista ',' o ']' nell'array JSON");
            ++pos_;
        }
    }

    bool parse_object(Value& out, int depth) {
        ++pos_; // skip {
        Value::Object obj;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            out = std::move(obj);
            return true;
        }
        while (true) {
            skip_ws();
            std::string key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (pos_ >= s_.size() || s_[pos_] != ':') return fail("Previsto ':' dopo la chiave JSON");
            ++pos_;
            Value val;
            if (!parse_value(val, depth)) return false;
            obj[std::move(key)] = std::move(val);
            skip_ws();
            if (pos_ >= s_.size()) return fail("Oggetto JSON non chiuso");
            if (s_[pos_] == '}') {
                ++pos_;
                out = std::move(obj);
                return true;
            }
            if (s_[pos_] != ',') return fail("Prevista ',' o '}' nell'oggetto JSON");
            ++pos_;
        }
    }

    std::string_view s_;
    size_t pos_ = 0;
    std::string err_;
};

} // namespace

ParseResult parse_builtin(std::string_view input) {
    return Parser(input).run();
}

std::string active_parser_backend() {
    // jansson validates + normalizes (rejecting duplicate keys), jsoncpp round-trips, then the typed AST is built.
    const auto jansson_probe = activator::jansson_validate_json("null");
    const auto jsoncpp_probe = activator::jsoncpp_roundtrip_json(jansson_probe.ok ? jansson_probe.normalized : "null");
    if (!jansson_probe.ok) return jansson_probe.backend + "-error";
    if (!jsoncpp_probe.ok) return jansson_probe.backend + "+" + jsoncpp_probe.backend + "-error";
    return jansson_probe.backend + "+" + jsoncpp_probe.backend;
}

ParseResult parse(std::string_view input) {
    const std::string raw(input);
    const auto validated = activator::jansson_validate_json(raw);
    if (!validated.ok) {
        return {false, nullptr, "jansson: " + validated.error};
    }
    const auto roundtripped = activator::jsoncpp_roundtrip_json(validated.normalized);
    if (!roundtripped.ok) {
        return {false, nullptr, "jsoncpp: " + roundtripped.error};
    }
    return parse_builtin(roundtripped.normalized);
}

} // namespace dante::json
