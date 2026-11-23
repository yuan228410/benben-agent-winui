#include "core/json.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace core {
namespace {

const std::string kEmptyString;

void appendUtf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

struct Parser {
    std::string_view text;
    size_t pos = 0;
    std::string error;

    bool fail(const char* message) {
        if (error.empty()) {
            error = std::string(message) + " at offset " + std::to_string(pos);
        }
        return false;
    }

    void skipSpace() {
        while (pos < text.size()) {
            const char c = text[pos];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos;
            } else {
                break;
            }
        }
    }

    bool value(Json& out) {
        skipSpace();
        if (pos >= text.size()) return fail("unexpected end of input");
        switch (text[pos]) {
            case '{':
                return object(out);
            case '[':
                return array(out);
            case '"': {
                std::string str;
                if (!string(str)) return false;
                out = Json(std::move(str));
                return true;
            }
            case 't':
                return literal("true", Json(true), out);
            case 'f':
                return literal("false", Json(false), out);
            case 'n':
                return literal("null", Json(nullptr), out);
            default:
                return number(out);
        }
    }

    bool literal(std::string_view word, Json parsed, Json& out) {
        if (text.substr(pos, word.size()) != word) return fail("invalid literal");
        pos += word.size();
        out = std::move(parsed);
        return true;
    }

    bool number(Json& out) {
        const size_t start = pos;
        if (pos < text.size() && text[pos] == '-') ++pos;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') ++pos;
        if (pos < text.size() && text[pos] == '.') {
            ++pos;
            while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') ++pos;
        }
        if (pos < text.size() && (text[pos] == 'e' || text[pos] == 'E')) {
            ++pos;
            if (pos < text.size() && (text[pos] == '+' || text[pos] == '-')) ++pos;
            while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') ++pos;
        }
        if (pos == start) return fail("invalid value");
        const std::string raw(text.substr(start, pos - start));
        char* end = nullptr;
        const double parsed = std::strtod(raw.c_str(), &end);
        if (end == nullptr || *end != '\0') return fail("invalid number");
        out = Json(parsed);
        return true;
    }

    bool string(std::string& out) {
        if (pos >= text.size() || text[pos] != '"') return fail("expected string");
        ++pos;
        out.clear();
        while (pos < text.size()) {
            const char c = text[pos++];
            if (c == '"') return true;
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos >= text.size()) return fail("unterminated escape");
            const char esc = text[pos++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (pos + 4 > text.size()) return fail("invalid unicode escape");
                    uint32_t cp = 0;
                    for (int i = 0; i < 4; ++i) {
                        const int digit = hexValue(text[pos + static_cast<size_t>(i)]);
                        if (digit < 0) return fail("invalid unicode escape");
                        cp = (cp << 4) | static_cast<uint32_t>(digit);
                    }
                    pos += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && pos + 6 <= text.size() &&
                        text[pos] == '\\' && text[pos + 1] == 'u') {
                        uint32_t low = 0;
                        bool valid = true;
                        for (int i = 0; i < 4; ++i) {
                            const int digit = hexValue(text[pos + 2 + static_cast<size_t>(i)]);
                            if (digit < 0) {
                                valid = false;
                                break;
                            }
                            low = (low << 4) | static_cast<uint32_t>(digit);
                        }
                        if (valid && low >= 0xDC00 && low <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                            pos += 6;
                        }
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default:
                    return fail("invalid escape");
            }
        }
        return fail("unterminated string");
    }

    bool array(Json& out) {
        ++pos;
        out = Json::makeArray();
        skipSpace();
        if (pos < text.size() && text[pos] == ']') {
            ++pos;
            return true;
        }
        while (true) {
            Json item;
            if (!value(item)) return false;
            out.push(item);
            skipSpace();
            if (pos >= text.size()) return fail("unterminated array");
            const char c = text[pos++];
            if (c == ']') return true;
            if (c != ',') return fail("expected ',' or ']'");
        }
    }

    bool object(Json& out) {
        ++pos;
        out = Json::makeObject();
        skipSpace();
        if (pos < text.size() && text[pos] == '}') {
            ++pos;
            return true;
        }
        while (true) {
            skipSpace();
            std::string key;
            if (!string(key)) return false;
            skipSpace();
            if (pos >= text.size() || text[pos] != ':') return fail("expected ':'");
            ++pos;
            Json item;
            if (!value(item)) return false;
            out.set(key, std::move(item));
            skipSpace();
            if (pos >= text.size()) return fail("unterminated object");
            const char c = text[pos++];
            if (c == '}') return true;
            if (c != ',') return fail("expected ',' or '}'");
        }
    }
};

void dumpString(std::string& out, const std::string& value) {
    out.push_back('"');
    for (const unsigned char c : value) {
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
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
                    out += buffer;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
}

}  // namespace

Json Json::makeObject() {
    Json out;
    out.type_ = Type::Object;
    return out;
}

Json Json::makeArray() {
    Json out;
    out.type_ = Type::Array;
    return out;
}

bool Json::boolean(bool fallback) const {
    return type_ == Type::Bool ? bool_ : fallback;
}

double Json::number(double fallback) const {
    return type_ == Type::Number ? number_ : fallback;
}

int64_t Json::integer(int64_t fallback) const {
    if (type_ != Type::Number) return fallback;
    if (number_ < static_cast<double>(std::numeric_limits<int64_t>::min()) ||
        number_ > static_cast<double>(std::numeric_limits<int64_t>::max())) {
        return fallback;
    }
    return static_cast<int64_t>(number_);
}

const std::string& Json::string() const {
    return type_ == Type::String ? string_ : kEmptyString;
}

const Json* Json::find(const std::string& key) const {
    if (type_ != Type::Object) return nullptr;
    for (const auto& entry : object_) {
        if (entry.first == key) return &entry.second;
    }
    return nullptr;
}

Json* Json::find(const std::string& key) {
    if (type_ != Type::Object) return nullptr;
    for (auto& entry : object_) {
        if (entry.first == key) return &entry.second;
    }
    return nullptr;
}

Json& Json::operator[](const std::string& key) {
    if (type_ != Type::Object) {
        type_ = Type::Object;
        object_.clear();
    }
    for (auto& entry : object_) {
        if (entry.first == key) return entry.second;
    }
    object_.emplace_back(key, Json());
    return object_.back().second;
}

void Json::set(const std::string& key, Json value) {
    (*this)[key] = std::move(value);
}

void Json::push(Json value) {
    if (type_ != Type::Array) {
        type_ = Type::Array;
        array_.clear();
    }
    array_.push_back(std::move(value));
}

size_t Json::size() const {
    if (type_ == Type::Array) return array_.size();
    if (type_ == Type::Object) return object_.size();
    if (type_ == Type::String) return string_.size();
    return 0;
}

Json Json::parse(std::string_view text, std::string* error) {
    Parser parser;
    parser.text = text;
    Json out;
    if (!parser.value(out)) {
        if (error != nullptr) *error = parser.error;
        return Json();
    }
    parser.skipSpace();
    if (parser.pos != text.size()) {
        if (error != nullptr) *error = "trailing characters at offset " + std::to_string(parser.pos);
        return Json();
    }
    if (error != nullptr) error->clear();
    return out;
}

void Json::dumpTo(std::string& out, int indent, int depth) const {
    const bool pretty = indent >= 0;
    const std::string pad = pretty ? std::string(static_cast<size_t>(indent * (depth + 1)), ' ') : std::string();
    const std::string closePad = pretty ? std::string(static_cast<size_t>(indent * depth), ' ') : std::string();
    const char* newline = pretty ? "\n" : "";

    switch (type_) {
        case Type::Null: out += "null"; break;
        case Type::Bool: out += bool_ ? "true" : "false"; break;
        case Type::Number: {
            if (std::isfinite(number_) && std::floor(number_) == number_ &&
                std::fabs(number_) < 1e15) {
                char buffer[32];
                std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(number_));
                out += buffer;
            } else {
                char buffer[40];
                std::snprintf(buffer, sizeof(buffer), "%.17g", number_);
                out += buffer;
            }
            break;
        }
        case Type::String: dumpString(out, string_); break;
        case Type::Array: {
            out.push_back('[');
            for (size_t i = 0; i < array_.size(); ++i) {
                if (i != 0) out.push_back(',');
                out += newline;
                out += pad;
                array_[i].dumpTo(out, indent, depth + 1);
            }
            if (!array_.empty()) {
                out += newline;
                out += closePad;
            }
            out.push_back(']');
            break;
        }
        case Type::Object: {
            out.push_back('{');
            for (size_t i = 0; i < object_.size(); ++i) {
                if (i != 0) out.push_back(',');
                out += newline;
                out += pad;
                dumpString(out, object_[i].first);
                out += pretty ? ": " : ":";
                object_[i].second.dumpTo(out, indent, depth + 1);
            }
            if (!object_.empty()) {
                out += newline;
                out += closePad;
            }
            out.push_back('}');
            break;
        }
    }
}

std::string Json::dump(int indent) const {
    std::string out;
    dumpTo(out, indent, 0);
    return out;
}

}  // namespace core
