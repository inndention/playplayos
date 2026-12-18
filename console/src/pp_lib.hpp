// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The parts of `pp` (the PlayPlay command line) that don't talk to the
// console: finding the action a command means, turning words into its
// arguments, and drawing the assistant's cards as text. Kept apart so the
// tests can check them without a running console.
#pragma once

#include "playplay/edit/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

namespace playplay::pp {

namespace json = playplay::json;

/// The catalog entry for an action, or null.
inline const json::Value* find_action(const json::Value& catalog, const std::string& name) {
    for (const auto& a : catalog.items())
        if (a["name"].str() == name)
            return &a;
    return nullptr;
}

/// Which action the words name: "switcher.take", "switcher take" or a bare
/// "take" that only one group has. `used` is how many words that took.
inline std::string resolve(const std::vector<std::string>& w, const json::Value& catalog, std::size_t& used) {
    used = 0;
    if (w.empty())
        return {};
    if (find_action(catalog, w[0])) {
        used = 1;
        return w[0];
    }
    if (w.size() >= 2) {
        const std::string two = w[0] + "." + w[1];
        if (find_action(catalog, two)) {
            used = 2;
            return two;
        }
    }
    // A group's verb with dashes: "pp io ptz-home" means io.ptz_home.
    if (w.size() >= 2) {
        std::string verb = w[1];
        std::replace(verb.begin(), verb.end(), '-', '_');
        if (find_action(catalog, w[0] + "." + verb)) {
            used = 2;
            return w[0] + "." + verb;
        }
    }
    return {};
}

/// One word as the type the action's schema wants.
inline std::optional<json::Value> coerce(const std::string& v, const json::Value& prop) {
    const std::string type = prop["type"].str();
    auto number = [&](bool whole) -> std::optional<json::Value> {
        if (v.empty())
            return std::nullopt;
        char* end = nullptr;
        const double d = std::strtod(v.c_str(), &end);
        if (end == v.c_str() || *end != '\0' || !std::isfinite(d))
            return std::nullopt;
        if (whole) {
            if (d != std::floor(d))
                return std::nullopt;
            return json::Value(std::int64_t(d));
        }
        return json::Value(d);
    };
    if (type == "integer")
        return number(true);
    if (type == "number")
        return number(false);
    if (type == "boolean") {
        std::string l = v;
        std::transform(l.begin(), l.end(), l.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (l == "true" || l == "yes" || l == "on" || l == "1")
            return json::Value(true);
        if (l == "false" || l == "no" || l == "off" || l == "0")
            return json::Value(false);
        return std::nullopt;
    }
    if (type == "array" || type == "object") {
        if (auto j = json::parse(v); j && (type == "array" ? j->is_array() : j->is_object()))
            return *j;
        if (type == "object")
            return std::nullopt;
        // A plain list: a,b,c (numbers stay numbers).
        json::Value arr = json::Value::array();
        std::size_t at = 0;
        while (at <= v.size()) {
            const std::size_t comma = v.find(',', at);
            const std::string part = v.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
            if (!part.empty()) {
                char* end = nullptr;
                const double d = std::strtod(part.c_str(), &end);
                if (end != part.c_str() && *end == '\0' && std::isfinite(d))
                    arr.push(d == std::floor(d) ? json::Value(std::int64_t(d)) : json::Value(d));
                else
                    arr.push(json::Value(part));
            }
            if (comma == std::string::npos)
                break;
            at = comma + 1;
        }
        return arr;
    }
    if (type.empty()) { // "any": a number when it reads as one, else the words
        if (auto n = number(true))
            return n;
        if (auto n = number(false))
            return n;
    }
    return json::Value(v);
}

/// The words after the action as its arguments: key=value pairs, one JSON
/// object, or bare values for the required parameters in order (then the
/// rest): `pp switcher preview 2` is {"source": 2}.
inline bool parse_args(const std::vector<std::string>& words, const json::Value& action, json::Value& out,
                       std::string& err) {
    out = json::Value::object();
    const json::Value& schema = action["input_schema"];
    const json::Value& props = schema["properties"];
    if (words.size() == 1 && !words[0].empty() && words[0][0] == '{') {
        auto j = json::parse(words[0]);
        if (!j || !j->is_object()) {
            err = "the arguments aren't a JSON object";
            return false;
        }
        out = *j;
        return true;
    }
    // The order bare values fill: required first, then the others.
    std::vector<std::string> order;
    for (const auto& r : schema["required"].items())
        order.push_back(r.str());
    for (const auto& member : props.members())
        if (std::find(order.begin(), order.end(), member.first) == order.end())
            order.push_back(member.first);
    std::size_t next = 0;
    for (const std::string& w : words) {
        std::string key, val;
        const std::size_t eq = w.find('=');
        if (eq != std::string::npos && eq > 0 && props.find(w.substr(0, eq))) {
            key = w.substr(0, eq);
            val = w.substr(eq + 1);
        } else {
            while (next < order.size() && out.find(order[next]))
                ++next;
            if (next >= order.size()) {
                err = "too many values: \"" + w + "\" (use name=value)";
                return false;
            }
            key = order[next++];
            val = w;
        }
        const json::Value* prop = props.find(key);
        auto v = coerce(val, prop ? *prop : json::Value());
        if (!v) {
            err = key + " wants " + (prop ? (*prop)["type"].str() : std::string("a value")) + ", not \"" + val + "\"";
            return false;
        }
        out[key] = std::move(*v);
    }
    for (const auto& r : schema["required"].items())
        if (!out.find(r.str())) {
            err = "missing " + r.str();
            return false;
        }
    return true;
}

/// A progress bar of `width` cells.
inline std::string bar(double frac, int width) {
    frac = std::clamp(frac, 0.0, 1.0);
    const int full = int(std::lround(frac * width));
    return "[" + std::string(std::size_t(full), '#') + std::string(std::size_t(width - full), '.') + "]";
}

/// A chat card as lines of text, for a terminal `width` columns wide.
inline std::string card_text(const json::Value& c, int width = 80) {
    const std::string kind = c["kind"].str();
    std::string out = "+- " + c["title"].str() + " ";
    if (int(out.size()) < width)
        out += std::string(std::size_t(width - int(out.size())), '-');
    out += "\n";
    auto line = [&](const std::string& s) {
        std::string t = s;
        if (int(t.size()) > width - 2)
            t = t.substr(0, std::size_t(width - 5)) + "...";
        out += "| " + t + "\n";
    };
    if (kind == "schedule") {
        std::string head = c["date"].str();
        if (!c["recipe"].str().empty())
            head += "  recipe " + c["recipe"].str();
        if (c["gap_ms"].as_int(0) > 0)
            head += "  " + std::to_string(c["gap_ms"].as_int(0) / 1000) + " s not filled";
        line(head);
        for (const auto& r : c["rows"].items())
            line(r["at"].str() + "  " + r["length"].str() + "  " + r["title"].str());
        if (!c["rows"].size())
            line("Nothing planned in this hour");
        for (const auto& w : c["warnings"].items())
            line("! " + w.str());
    } else if (kind == "week") {
        // One letter a recipe, a dot for an empty hour; the key below.
        std::vector<std::string> names;
        line("Week of " + c["monday"].str() + "   hours 0.........1.........2...");
        static const char* const kShort[7] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
        std::size_t d = 0;
        for (const auto& day : c["days"].items()) {
            std::string row = std::string(d < 7 ? kShort[d] : "?") + "  ";
            for (const auto& h : day["hours"].items()) {
                const std::string r = h.str();
                if (r.empty()) {
                    row += '.';
                    continue;
                }
                auto it = std::find(names.begin(), names.end(), r);
                if (it == names.end()) {
                    names.push_back(r);
                    it = names.end() - 1;
                }
                const std::size_t i = std::size_t(it - names.begin());
                row += i < 26 ? char('A' + i) : '+';
            }
            line(row);
            ++d;
        }
        for (std::size_t i = 0; i < names.size() && i < 26; ++i)
            line(std::string(1, char('A' + i)) + " = " + names[i]);
    } else if (kind == "preview") {
        line("Showing: " + c["showing"].str());
        line("Program: " + c["program"].str() + "   Preview: " + c["preview"].str());
        std::string g = "Lower third " + std::string(c["lower_third"].as_bool() ? "on" : "off") + "   Crawl " +
                        (c["crawl"].as_bool() ? "on" : "off");
        if (!c["cg"].str().empty())
            g += "   CG " + c["cg"].str() + " (" + c["cg_phase"].str() + ")";
        line(g);
    } else if (kind == "graphic") {
        line("Graphic " + c["name"].str() + ": " +
             (c["phase"].str().empty() || c["phase"].str() == "off" ? "not on air" : "on air, " + c["phase"].str()));
        const json::Value& els = c["graphic"]["elements"];
        line(std::to_string(els.size()) + " elements; open the CG editor on the console to see it");
    } else if (kind == "transfers" || kind == "render") {
        if (!c["items"].size())
            line(kind == "render" ? "No render jobs" : "No copies or sends yet");
        for (const auto& t : c["items"].items()) {
            const double total = t["total"].as_number(0), done = t["done"].as_number(0);
            const double frac = total > 0 ? done / total : (t["state"].str() == "done" ? 1.0 : t["progress"].as_number(0));
            const std::string what = t["what"].is_string() ? t["what"].str() : t["name"].str();
            line(bar(frac, 20) + " " + std::to_string(int(std::lround(frac * 100))) + "%  " + t["state"].str() + "  " +
                 what);
            if (!t["note"].str().empty())
                line("    " + t["note"].str());
        }
    } else {
        line(json::dump(c));
    }
    out += "+" + std::string(std::size_t(std::max(0, width - 1)), '-') + "\n";
    return out;
}

} // namespace playplay::pp
