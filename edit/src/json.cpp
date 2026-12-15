// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/edit/json.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>

namespace playplay::json {

namespace {
const std::string kEmpty;
const List kNoItems;
const std::vector<Member> kNoMembers;
const Value kNull;
} // namespace

std::int64_t Value::as_int(std::int64_t def) const noexcept {
    if (!is_number() || !std::isfinite(n_)) return def;
    if (n_ > 9.2e18 || n_ < -9.2e18) return def;
    return std::int64_t(std::llround(n_));
}

const std::string& Value::as_string() const noexcept { return is_string() ? s_ : kEmpty; }
const List& Value::items() const noexcept { return is_array() ? a_ : kNoItems; }
List& Value::items() {
    if (type_ != Type::Array) {
        *this = array();
    }
    return a_;
}
std::size_t Value::size() const noexcept { return is_array() ? a_.size() : is_object() ? o_.size() : 0; }
const std::vector<Member>& Value::members() const noexcept { return is_object() ? o_ : kNoMembers; }

const Value* Value::find(std::string_view key) const noexcept {
    if (!is_object()) return nullptr;
    for (const auto& m : o_)
        if (m.first == key) return &m.second;
    return nullptr;
}
Value* Value::find(std::string_view key) noexcept {
    if (!is_object()) return nullptr;
    for (auto& m : o_)
        if (m.first == key) return &m.second;
    return nullptr;
}
const Value& Value::operator[](std::string_view key) const noexcept {
    const Value* v = find(key);
    return v ? *v : kNull;
}
Value& Value::operator[](std::string_view key) {
    if (type_ != Type::Object) *this = object();
    if (Value* v = find(key)) return *v;
    o_.emplace_back(std::string(key), Value());
    return o_.back().second;
}
bool Value::erase(std::string_view key) {
    if (!is_object()) return false;
    for (auto it = o_.begin(); it != o_.end(); ++it)
        if (it->first == key) {
            o_.erase(it);
            return true;
        }
    return false;
}

bool operator==(const Value& a, const Value& b) {
    if (a.type_ != b.type_) return false;
    switch (a.type_) {
    case Value::Type::Null: return true;
    case Value::Type::Bool: return a.b_ == b.b_;
    case Value::Type::Number: return a.n_ == b.n_;
    case Value::Type::String: return a.s_ == b.s_;
    case Value::Type::Array: return a.a_ == b.a_;
    case Value::Type::Object: return a.o_ == b.o_;
    }
    return false;
}

// --- parsing ---------------------------------------------------------------------

namespace {

struct Parser {
    std::string_view t;
    std::size_t i = 0;
    std::string err;
    int depth = 0;

    bool fail(const char* why) {
        if (err.empty()) err = why;
        return false;
    }
    void space() {
        while (i < t.size() && (t[i] == ' ' || t[i] == '\t' || t[i] == '\n' || t[i] == '\r')) ++i;
    }
    bool word(std::string_view w) {
        if (t.substr(i, w.size()) != w) return fail("unknown word");
        i += w.size();
        return true;
    }
    static void utf8(std::uint32_t cp, std::string& out) {
        if (cp < 0x80) {
            out += char(cp);
        } else if (cp < 0x800) {
            out += char(0xC0 | (cp >> 6));
            out += char(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += char(0xE0 | (cp >> 12));
            out += char(0x80 | ((cp >> 6) & 0x3F));
            out += char(0x80 | (cp & 0x3F));
        } else {
            out += char(0xF0 | (cp >> 18));
            out += char(0x80 | ((cp >> 12) & 0x3F));
            out += char(0x80 | ((cp >> 6) & 0x3F));
            out += char(0x80 | (cp & 0x3F));
        }
    }
    bool hex4(std::uint32_t& v) {
        if (i + 4 > t.size()) return fail("short \\u escape");
        v = 0;
        for (int k = 0; k < 4; ++k) {
            char c = t[i++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= std::uint32_t(c - '0');
            else if (c >= 'a' && c <= 'f') v |= std::uint32_t(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= std::uint32_t(c - 'A' + 10);
            else return fail("bad \\u escape");
        }
        return true;
    }
    bool string(std::string& out) {
        ++i; // opening quote
        while (true) {
            if (i >= t.size()) return fail("string not closed");
            char c = t[i++];
            if (c == '"') return true;
            if (std::uint8_t(c) < 0x20) return fail("control character in string");
            if (c != '\\') {
                out += c;
                continue;
            }
            if (i >= t.size()) return fail("string not closed");
            char e = t[i++];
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
                std::uint32_t cp = 0;
                if (!hex4(cp)) return false;
                if (cp >= 0xD800 && cp < 0xDC00) {
                    std::uint32_t lo = 0;
                    if (t.substr(i, 2) != "\\u") return fail("lone surrogate");
                    i += 2;
                    if (!hex4(lo)) return false;
                    if (lo < 0xDC00 || lo > 0xDFFF) return fail("lone surrogate");
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                } else if (cp >= 0xDC00 && cp < 0xE000) {
                    return fail("lone surrogate");
                }
                utf8(cp, out);
                break;
            }
            default: return fail("bad escape");
            }
        }
    }
    bool number(Value& out) {
        std::size_t s = i;
        if (i < t.size() && t[i] == '-') ++i;
        if (i >= t.size()) return fail("bad number");
        if (t[i] == '0') {
            ++i;
        } else if (t[i] >= '1' && t[i] <= '9') {
            while (i < t.size() && t[i] >= '0' && t[i] <= '9') ++i;
        } else {
            return fail("bad number");
        }
        if (i < t.size() && t[i] == '.') {
            ++i;
            if (i >= t.size() || t[i] < '0' || t[i] > '9') return fail("bad number");
            while (i < t.size() && t[i] >= '0' && t[i] <= '9') ++i;
        }
        if (i < t.size() && (t[i] == 'e' || t[i] == 'E')) {
            ++i;
            if (i < t.size() && (t[i] == '+' || t[i] == '-')) ++i;
            if (i >= t.size() || t[i] < '0' || t[i] > '9') return fail("bad number");
            while (i < t.size() && t[i] >= '0' && t[i] <= '9') ++i;
        }
        double d = 0;
        auto r = std::from_chars(t.data() + s, t.data() + i, d);
        if (r.ec != std::errc() && r.ec != std::errc::result_out_of_range) return fail("bad number");
        out = Value(d);
        return true;
    }
    bool value(Value& out) {
        if (++depth > 256) return fail("nested too deeply");
        space();
        if (i >= t.size()) return fail("unexpected end");
        bool ok = false;
        char c = t[i];
        if (c == '{') {
            ++i;
            out = Value::object();
            space();
            if (i < t.size() && t[i] == '}') {
                ++i;
                ok = true;
            } else {
                while (true) {
                    space();
                    if (i >= t.size() || t[i] != '"') {
                        ok = fail("expected a key");
                        break;
                    }
                    std::string key;
                    if (!string(key)) break;
                    space();
                    if (i >= t.size() || t[i] != ':') {
                        ok = fail("expected ':'");
                        break;
                    }
                    ++i;
                    Value v;
                    if (!value(v)) break;
                    if (Value* old = out.find(key)) *old = std::move(v); // last one wins
                    else out[key] = std::move(v);
                    space();
                    if (i < t.size() && t[i] == ',') {
                        ++i;
                        continue;
                    }
                    if (i < t.size() && t[i] == '}') {
                        ++i;
                        ok = true;
                    } else {
                        ok = fail("expected ',' or '}'");
                    }
                    break;
                }
            }
        } else if (c == '[') {
            ++i;
            out = Value::array();
            space();
            if (i < t.size() && t[i] == ']') {
                ++i;
                ok = true;
            } else {
                while (true) {
                    Value v;
                    if (!value(v)) break;
                    out.push(std::move(v));
                    space();
                    if (i < t.size() && t[i] == ',') {
                        ++i;
                        continue;
                    }
                    if (i < t.size() && t[i] == ']') {
                        ++i;
                        ok = true;
                    } else {
                        ok = fail("expected ',' or ']'");
                    }
                    break;
                }
            }
        } else if (c == '"') {
            std::string s;
            ok = string(s);
            if (ok) out = Value(std::move(s));
        } else if (c == 't') {
            ok = word("true");
            out = Value(true);
        } else if (c == 'f') {
            ok = word("false");
            out = Value(false);
        } else if (c == 'n') {
            ok = word("null");
            out = Value();
        } else {
            ok = number(out);
        }
        --depth;
        return ok;
    }
};

void write(const Value& v, std::string& o, int indent, int level) {
    auto nl = [&](int lv) {
        if (indent <= 0) return;
        o += '\n';
        o.append(std::size_t(indent * lv), ' ');
    };
    switch (v.type()) {
    case Value::Type::Null: o += "null"; break;
    case Value::Type::Bool: o += v.as_bool() ? "true" : "false"; break;
    case Value::Type::Number: {
        double d = v.as_number();
        if (!std::isfinite(d)) {
            o += "null";
            break;
        }
        char buf[32];
        if (d == std::floor(d) && std::fabs(d) < 1e15) {
            std::snprintf(buf, sizeof buf, "%lld", static_cast<long long>(d));
        } else {
            auto r = std::to_chars(buf, buf + sizeof buf - 1, d);
            *r.ptr = 0;
        }
        o += buf;
        break;
    }
    case Value::Type::String: o += quote(v.as_string()); break;
    case Value::Type::Array: {
        if (v.items().empty()) {
            o += "[]";
            break;
        }
        o += '[';
        bool first = true;
        for (const auto& it : v.items()) {
            if (!first) o += ',';
            first = false;
            nl(level + 1);
            write(it, o, indent, level + 1);
        }
        nl(level);
        o += ']';
        break;
    }
    case Value::Type::Object: {
        if (v.members().empty()) {
            o += "{}";
            break;
        }
        o += '{';
        bool first = true;
        for (const auto& [k, it] : v.members()) {
            if (!first) o += ',';
            first = false;
            nl(level + 1);
            o += quote(k);
            o += indent > 0 ? ": " : ":";
            write(it, o, indent, level + 1);
        }
        nl(level);
        o += '}';
        break;
    }
    }
}

} // namespace

std::optional<Value> parse(std::string_view text, ParseError* err) {
    Parser p;
    p.t = text;
    Value v;
    bool ok = p.value(v);
    if (ok) {
        p.space();
        if (p.i != text.size()) ok = p.fail("text after the value");
    }
    if (!ok) {
        if (err) *err = {p.i, p.err};
        return std::nullopt;
    }
    return v;
}

std::string dump(const Value& v, int indent) {
    std::string o;
    write(v, o, indent, 0);
    return o;
}

std::string quote(std::string_view s) {
    std::string o;
    o.reserve(s.size() + 2);
    o += '"';
    for (char c : s) {
        switch (c) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        case '\b': o += "\\b"; break;
        case '\f': o += "\\f"; break;
        default:
            if (std::uint8_t(c) < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", unsigned(std::uint8_t(c)));
                o += buf;
            } else {
                o += c;
            }
        }
    }
    o += '"';
    return o;
}

} // namespace playplay::json
