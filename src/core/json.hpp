#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace core {

class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    using Array = std::vector<Json>;
    using Object = std::vector<std::pair<std::string, Json>>;

    Json() = default;
    Json(std::nullptr_t) {}
    explicit Json(bool value) : type_(Type::Bool), bool_(value) {}
    explicit Json(double value) : type_(Type::Number), number_(value) {}
    explicit Json(int value) : type_(Type::Number), number_(value) {}
    explicit Json(int64_t value) : type_(Type::Number), number_(static_cast<double>(value)) {}
    Json(const char* value) : type_(Type::String), string_(value != nullptr ? value : "") {}
    Json(std::string value) : type_(Type::String), string_(std::move(value)) {}

    static Json makeObject();
    static Json makeArray();

    Type type() const { return type_; }
    bool isNull() const { return type_ == Type::Null; }
    bool isBool() const { return type_ == Type::Bool; }
    bool isNumber() const { return type_ == Type::Number; }
    bool isString() const { return type_ == Type::String; }
    bool isArray() const { return type_ == Type::Array; }
    bool isObject() const { return type_ == Type::Object; }

    bool boolean(bool fallback = false) const;
    double number(double fallback = 0.0) const;
    int64_t integer(int64_t fallback = 0) const;
    const std::string& string() const;

    const Array& array() const { return array_; }
    Array& array() { return array_; }
    const Object& object() const { return object_; }
    Object& object() { return object_; }

    const Json* find(const std::string& key) const;
    Json* find(const std::string& key);
    Json& operator[](const std::string& key);
    void set(const std::string& key, Json value);
    void push(Json value);
    size_t size() const;

    static Json parse(std::string_view text, std::string* error = nullptr);
    std::string dump(int indent = -1) const;

private:
    void dumpTo(std::string& out, int indent, int depth) const;

    Type type_ = Type::Null;
    bool bool_ = false;
    double number_ = 0.0;
    std::string string_;
    Array array_;
    Object object_;
};

}  // namespace core
