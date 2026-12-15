// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// A small JSON value for project files and model APIs. Objects keep their
// keys in the order they were read or set, so a file saved again looks the
// same and keys this program doesn't know are kept.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace playplay::json {

class Value;
using List = std::vector<Value>;
using Member = std::pair<std::string, Value>;

class Value {
  public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    Value() = default;
    Value(std::nullptr_t) {}
    Value(bool b) : type_(Type::Bool), b_(b) {}
    Value(int n) : type_(Type::Number), n_(n) {}
    Value(std::int64_t n) : type_(Type::Number), n_(double(n)) {}
    Value(double n) : type_(Type::Number), n_(n) {}
    Value(const char* s) : type_(Type::String), s_(s) {}
    Value(std::string s) : type_(Type::String), s_(std::move(s)) {}
    Value(std::string_view s) : type_(Type::String), s_(s) {}
    static Value array() { Value v; v.type_ = Type::Array; return v; }
    static Value object() { Value v; v.type_ = Type::Object; return v; }

    Type type() const noexcept { return type_; }
    bool is_null() const noexcept { return type_ == Type::Null; }
    bool is_bool() const noexcept { return type_ == Type::Bool; }
    bool is_number() const noexcept { return type_ == Type::Number; }
    bool is_string() const noexcept { return type_ == Type::String; }
    bool is_array() const noexcept { return type_ == Type::Array; }
    bool is_object() const noexcept { return type_ == Type::Object; }

    bool as_bool(bool def = false) const noexcept { return is_bool() ? b_ : def; }
    double as_number(double def = 0) const noexcept { return is_number() ? n_ : def; }
    std::int64_t as_int(std::int64_t def = 0) const noexcept;
    const std::string& as_string() const noexcept; ///< "" when not a string
    std::string str(std::string_view def = {}) const { return is_string() ? s_ : std::string(def); }

    // Arrays
    const List& items() const noexcept;
    List& items(); ///< turns null into an empty array
    void push(Value v) { items().push_back(std::move(v)); }
    std::size_t size() const noexcept;

    // Objects
    const std::vector<Member>& members() const noexcept;
    const Value* find(std::string_view key) const noexcept;
    Value* find(std::string_view key) noexcept;
    /// The member, or a shared null when absent (reading).
    const Value& operator[](std::string_view key) const noexcept;
    /// The member, added as null when absent (writing; turns null into an object).
    Value& operator[](std::string_view key);
    bool erase(std::string_view key);

    friend bool operator==(const Value& a, const Value& b);

  private:
    Type type_ = Type::Null;
    bool b_ = false;
    double n_ = 0;
    std::string s_;
    List a_;
    std::vector<Member> o_;
};

struct ParseError {
    std::size_t offset = 0;
    std::string reason;
};

/// Parses a whole JSON text (RFC 8259); nothing but space may follow it.
std::optional<Value> parse(std::string_view text, ParseError* err = nullptr);
/// Writes JSON; `indent` 0 is one line, otherwise pretty with that many spaces.
std::string dump(const Value& v, int indent = 0);
std::string quote(std::string_view s); ///< a JSON string literal

} // namespace playplay::json
