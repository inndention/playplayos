// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The brief, the script writers, the speech rewriter and scene timing.
#include "playplay/spot/spot.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <numeric>

namespace playplay::spot {

namespace {

bool one_of(std::string_view v, auto const& list) {
    return std::find(list.begin(), list.end(), v) != list.end();
}

std::string trim(std::string_view s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

std::string hex6(std::uint32_t c) {
    char buf[8];
    std::snprintf(buf, sizeof buf, "%06X", unsigned(c & 0xFFFFFF));
    return buf;
}

std::uint32_t parse_hex(const json::Value& v, std::uint32_t def) {
    if (!v.is_string()) return def;
    std::string s = v.as_string();
    if (!s.empty() && s[0] == '#') s.erase(0, 1);
    if (s.size() != 6) return def;
    std::uint32_t out = 0;
    for (char c : s) {
        int d = std::isdigit(static_cast<unsigned char>(c)) ? c - '0'
                : (c >= 'a' && c <= 'f')                   ? c - 'a' + 10
                : (c >= 'A' && c <= 'F')                   ? c - 'A' + 10
                                                           : -1;
        if (d < 0) return def;
        out = out * 16 + std::uint32_t(d);
    }
    return out;
}

/// Ends with . ! or ? so the voice pauses.
std::string sentence(std::string s) {
    s = trim(s);
    if (s.empty()) return s;
    char last = s.back();
    if (last != '.' && last != '!' && last != '?') s += '.';
    return s;
}

} // namespace

// --- the brief ---------------------------------------------------------------------

json::Value to_json(const Brief& b) {
    json::Value v = json::Value::object();
    v["kind"] = b.kind;
    v["name"] = b.name;
    v["headline"] = b.headline;
    json::Value pts = json::Value::array();
    for (const auto& p : b.points) pts.push(p);
    v["points"] = std::move(pts);
    v["action"] = b.action;
    v["contact"] = b.contact;
    v["seconds"] = b.seconds;
    v["aspect"] = b.aspect;
    v["mood"] = b.mood;
    v["writer"] = b.writer;
    v["route"] = b.route;
    v["seed"] = std::int64_t(b.seed);
    auto& vo = v["voice"];
    vo["engine"] = b.voice.engine;
    vo["name"] = b.voice.name;
    vo["model"] = b.voice.model;
    vo["speed"] = b.voice.speed;
    auto& mu = v["music"];
    mu["source"] = b.music.source;
    mu["file"] = b.music.file;
    mu["level_db"] = b.music.level_db;
    mu["duck"] = b.music.duck;
    auto& lo = v["look"];
    lo["layout"] = b.look.layout;
    lo["colour_a"] = hex6(b.look.colour_a);
    lo["colour_b"] = hex6(b.look.colour_b);
    lo["accent"] = hex6(b.look.accent);
    lo["photo"] = b.look.photo;
    lo["dip"] = b.look.dip;
    lo["font"] = b.look.font;
    return v;
}

Brief brief_from_json(const json::Value& v) {
    Brief b;
    b.kind = v["kind"].str(b.kind);
    b.name = v["name"].str();
    b.headline = v["headline"].str();
    for (const auto& p : v["points"].items())
        if (p.is_string()) b.points.push_back(p.as_string());
    b.action = v["action"].str();
    b.contact = v["contact"].str();
    b.seconds = int(v["seconds"].as_int(b.seconds));
    b.aspect = v["aspect"].str(b.aspect);
    b.mood = v["mood"].str(b.mood);
    b.writer = v["writer"].str(b.writer);
    b.route = v["route"].str(b.route);
    b.seed = std::uint32_t(v["seed"].as_int(b.seed));
    const auto& vo = v["voice"];
    b.voice.engine = vo["engine"].str(b.voice.engine);
    b.voice.name = vo["name"].str();
    b.voice.model = vo["model"].str();
    b.voice.speed = vo["speed"].as_number(b.voice.speed);
    const auto& mu = v["music"];
    b.music.source = mu["source"].str(b.music.source);
    b.music.file = mu["file"].str();
    b.music.level_db = mu["level_db"].as_number(b.music.level_db);
    b.music.duck = mu["duck"].str(b.music.duck);
    const auto& lo = v["look"];
    b.look.layout = lo["layout"].str(b.look.layout);
    b.look.colour_a = parse_hex(lo["colour_a"], b.look.colour_a);
    b.look.colour_b = parse_hex(lo["colour_b"], b.look.colour_b);
    b.look.accent = parse_hex(lo["accent"], b.look.accent);
    b.look.photo = lo["photo"].str();
    b.look.dip = lo["dip"].as_bool(false);
    b.look.font = lo["font"].str();
    return b;
}

std::vector<std::string> validate(const Brief& b) {
    std::vector<std::string> out;
    if (!one_of(b.kind, kKinds)) out.push_back("kind must be ad, promo, psa or announcement");
    if (trim(b.name).empty()) out.push_back("the spot needs a name (the business, show or cause)");
    if (b.seconds < Limits::min_seconds || b.seconds > Limits::max_seconds)
        out.push_back("length must be 5 to 120 seconds");
    if (!one_of(b.aspect, kAspects)) out.push_back("aspect must be 16:9, 9:16, 1:1 or 4:5");
    if (!one_of(b.mood, kMoods)) out.push_back("unknown mood: " + b.mood);
    if (b.writer != "rules" && b.writer != "model") out.push_back("writer must be rules or model");
    if (b.points.size() > Limits::max_points) out.push_back("at most 10 points");
    auto long_text = [&](const std::string& s) { return s.size() > Limits::max_text; };
    if (long_text(b.name) || long_text(b.headline) || long_text(b.action) || long_text(b.contact) ||
        std::any_of(b.points.begin(), b.points.end(), long_text))
        out.push_back("a field is longer than 400 characters");
    const std::string& e = b.voice.engine;
    if (e != "auto" && e != "kokoro" && e != "piper" && e != "espeak" && e != "none")
        out.push_back("voice engine must be auto, kokoro, piper, espeak or none");
    if (e == "kokoro" && !b.voice.name.empty() &&
        (b.voice.name.size() > 3 || b.voice.name.find_first_not_of("0123456789") != std::string::npos))
        out.push_back("a Kokoro voice is a speaker number");
    if (e == "piper" && b.voice.model.empty()) out.push_back("piper needs a voice model file");
    if (b.voice.speed < Limits::speed_min || b.voice.speed > Limits::speed_max)
        out.push_back("voice speed must be 0.5 to 1.6");
    const std::string& m = b.music.source;
    if (m != "none" && m != "composed" && m != "file") out.push_back("music must be none, composed or file");
    if (m == "file" && b.music.file.empty()) out.push_back("music from a file needs the file");
    if (b.music.level_db < Limits::level_min_db || b.music.level_db > Limits::level_max_db)
        out.push_back("music level must be -40 to -6 dB");
    if (!one_of(b.music.duck, kDucks)) out.push_back("duck must be off, light, normal or strong");
    if (!one_of(b.look.layout, kLayouts)) out.push_back("layout must be standard, center or lower");
    return out;
}

std::string default_action(std::string_view kind) {
    if (kind == "ad") return "Stop in today";
    if (kind == "promo") return "Don't miss it";
    if (kind == "psa") return "Learn more";
    return "";
}

// --- the script --------------------------------------------------------------------

json::Value to_json(const Script& s) {
    json::Value v = json::Value::object();
    json::Value sc = json::Value::array();
    for (const auto& x : s.scenes) {
        json::Value o = json::Value::object();
        o["headline"] = x.headline;
        o["sub"] = x.sub;
        o["narration"] = x.narration;
        sc.push(std::move(o));
    }
    v["scenes"] = std::move(sc);
    json::Value notes = json::Value::array();
    for (const auto& n : s.notes) notes.push(n);
    v["notes"] = std::move(notes);
    v["written_by"] = s.written_by;
    return v;
}

Script script_from_json(const json::Value& v) {
    Script s;
    for (const auto& o : v["scenes"].items())
        s.scenes.push_back({o["headline"].str(), o["sub"].str(), o["narration"].str()});
    for (const auto& n : v["notes"].items())
        if (n.is_string()) s.notes.push_back(n.as_string());
    s.written_by = v["written_by"].str();
    return s;
}

int count_words(std::string_view s) {
    int n = 0;
    bool in = false;
    for (char c : s) {
        bool sp = std::isspace(static_cast<unsigned char>(c));
        if (!sp && !in) ++n;
        in = !sp;
    }
    return n;
}

int word_budget(double seconds, double speed) {
    // about 2.5 spoken words a second, less a second for breaths and the
    // music's tail
    return std::max(3, int(std::floor((seconds - 1.0) * 2.5 * speed)));
}

Script write_script(const Brief& b) {
    Script s;
    s.written_by = "rules";
    const std::string name = trim(b.name);
    const std::string head = trim(b.headline);
    std::string action = trim(b.action).empty() ? default_action(b.kind) : trim(b.action);
    const std::string contact = trim(b.contact);
    const int budget = word_budget(b.seconds, b.voice.speed);

    Scene open;
    open.headline = name;
    open.sub = head;
    open.narration = head.empty() ? sentence(name) : sentence(head);
    if (!head.empty() && head.find(name) == std::string::npos) open.narration = sentence(name) + " " + open.narration;

    Scene close;
    close.headline = action.empty() ? name : action;
    close.sub = contact;
    std::string said;
    if (!action.empty()) said = sentence(action);
    if (!contact.empty()) said += (said.empty() ? "" : " ") + sentence(contact);
    if (said.empty()) said = sentence(name);
    close.narration = said;

    // a very short spot: one scene that says it all
    const int both = count_words(open.narration) + count_words(close.narration);
    if (b.seconds < 10 || both > budget) {
        Scene one;
        one.headline = name;
        one.sub = contact.empty() ? head : contact;
        one.narration = count_words(open.narration) <= budget ? open.narration : sentence(name);
        if (!action.empty() && count_words(one.narration) + count_words(action) <= budget)
            one.narration += " " + sentence(action);
        s.scenes.push_back(std::move(one));
        if (!b.points.empty()) s.notes.push_back("too short for the points: none were used");
        return s;
    }

    s.scenes.push_back(std::move(open));
    int used = both;
    const std::size_t room = std::size_t(Limits::max_scenes - 2);
    std::size_t kept = 0;
    for (const auto& raw : b.points) {
        std::string p = trim(raw);
        if (p.empty()) continue;
        int w = count_words(p);
        if (kept >= room || used + w > budget) {
            s.notes.push_back("left out, no time: " + p);
            continue;
        }
        Scene sc;
        sc.headline = p;
        sc.narration = sentence(p);
        s.scenes.push_back(std::move(sc));
        used += w;
        ++kept;
    }
    s.scenes.push_back(std::move(close));
    return s;
}

edit::ai::Request script_request(const Brief& b) {
    edit::ai::Request r;
    r.route = b.route.empty() ? "sonnet" : b.route;
    r.max_tokens = 2000;
    const int budget = word_budget(b.seconds, b.voice.speed);
    r.system =
        "You write short broadcast spots for television. Answer with JSON only, no other text: "
        "{\"scenes\":[{\"headline\":\"...\",\"sub\":\"...\",\"narration\":\"...\"}]}. "
        "headline is the big text on screen (at most 7 words), sub is a smaller line (may be empty), "
        "narration is what the announcer says during that scene. Use only facts from the brief; "
        "never invent prices, dates, phone numbers or claims. Keep it warm and plain.";
    std::string brief = "Kind: " + b.kind + "\nName: " + b.name + "\nHeadline: " + b.headline + "\nPoints:\n";
    for (const auto& p : b.points) brief += "- " + p + "\n";
    std::string action = b.action.empty() ? default_action(b.kind) : b.action;
    brief += "Call to action: " + action + "\nContact: " + b.contact + "\n";
    brief += "Length: " + std::to_string(b.seconds) + " seconds. The whole narration must be at most " +
             std::to_string(budget) + " words, in 1 to " + std::to_string(Limits::max_scenes) +
             " scenes. The last scene carries the call to action and the contact.";
    r.messages = {{"user", brief}};
    return r;
}

std::optional<Script> script_from_reply(std::string_view reply) {
    // the outermost {...} in the answer
    std::size_t a = reply.find('{');
    std::size_t z = reply.rfind('}');
    if (a == std::string_view::npos || z == std::string_view::npos || z < a) return std::nullopt;
    auto v = json::parse(reply.substr(a, z - a + 1));
    if (!v || !(*v)["scenes"].is_array()) return std::nullopt;
    Script s;
    for (const auto& o : (*v)["scenes"].items()) {
        Scene sc{trim(o["headline"].str()), trim(o["sub"].str()), trim(o["narration"].str())};
        if (sc.headline.empty() && sc.narration.empty()) continue;
        if (sc.headline.size() > Limits::max_text || sc.sub.size() > Limits::max_text ||
            sc.narration.size() > Limits::max_text)
            return std::nullopt;
        s.scenes.push_back(std::move(sc));
    }
    if (s.scenes.empty() || s.scenes.size() > std::size_t(Limits::max_scenes)) return std::nullopt;
    return s;
}

Script write_script(const Brief& b, const edit::ai::Harness& h) {
    auto res = h.complete(script_request(b));
    if (res.ok) {
        if (auto s = script_from_reply(res.text)) {
            s->written_by = edit::ai::to_string(res.answered_by);
            int words = 0;
            for (const auto& sc : s->scenes) words += count_words(sc.narration);
            if (words > word_budget(b.seconds, b.voice.speed) + 4)
                s->notes.push_back("the model's script runs long (" + std::to_string(words) + " words)");
            return *s;
        }
        Script r = write_script(b);
        r.notes.push_back("the model's answer wasn't a script, so the rules wrote it");
        return r;
    }
    Script r = write_script(b);
    r.notes.push_back("no model answered (" + res.error + "), so the rules wrote it");
    return r;
}

// --- speakable text ----------------------------------------------------------------

namespace {

const char* kOnes[] = {"zero",    "one",     "two",       "three",    "four",     "five",    "six",
                       "seven",   "eight",   "nine",      "ten",      "eleven",   "twelve",  "thirteen",
                       "fourteen", "fifteen", "sixteen",  "seventeen", "eighteen", "nineteen"};
const char* kTens[] = {"", "", "twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"};

std::string under_thousand(int n) {
    std::string s;
    if (n >= 100) {
        s = std::string(kOnes[n / 100]) + " hundred";
        n %= 100;
        if (n) s += " ";
    }
    if (n >= 20) {
        s += kTens[n / 10];
        if (n % 10) s += std::string("-") + kOnes[n % 10];
    } else if (n > 0 || s.empty()) {
        s += kOnes[n];
    }
    return s;
}

std::string ordinal_words(std::int64_t n) {
    std::string w = number_words(n);
    struct R { const char* from; const char* to; };
    static const R rules[] = {{"one", "first"},   {"two", "second"}, {"three", "third"}, {"five", "fifth"},
                              {"eight", "eighth"}, {"nine", "ninth"}, {"twelve", "twelfth"}};
    for (const auto& r : rules) {
        std::size_t L = std::string_view(r.from).size();
        if (w.size() >= L && w.compare(w.size() - L, L, r.from) == 0) return w.substr(0, w.size() - L) + r.to;
    }
    if (!w.empty() && w.back() == 'y') return w.substr(0, w.size() - 1) + "ieth";
    return w + "th";
}

std::string digits_words(std::string_view d) {
    std::string s;
    for (char c : d) {
        if (!std::isdigit(static_cast<unsigned char>(c))) continue;
        if (!s.empty()) s += ' ';
        s += kOnes[c - '0'];
    }
    return s;
}

std::string year_words(int y) {
    if (y >= 2000 && y < 2010) return number_words(y);
    int hi = y / 100, lo = y % 100;
    std::string s = under_thousand(hi);
    if (lo == 0) return s + " hundred";
    if (lo < 10) return s + " oh " + kOnes[lo];
    return s + " " + under_thousand(lo);
}

struct Abbrev { const char* from; const char* to; };
const Abbrev kStreet[] = {{"St.", "Street"},     {"Ave.", "Avenue"}, {"Rd.", "Road"},   {"Blvd.", "Boulevard"},
                          {"Hwy.", "Highway"},   {"Ln.", "Lane"},    {"Ct.", "Court"},  {"Pkwy.", "Parkway"},
                          {"Mon.", "Monday"},    {"Tue.", "Tuesday"}, {"Wed.", "Wednesday"},
                          {"Thu.", "Thursday"},  {"Fri.", "Friday"}, {"Sat.", "Saturday"}, {"Sun.", "Sunday"},
                          {"Jan.", "January"},   {"Feb.", "February"}, {"Aug.", "August"},
                          {"Sept.", "September"}, {"Oct.", "October"}, {"Nov.", "November"},
                          {"Dec.", "December"},  {"approx.", "about"}, {"w/", "with"}, {"&", "and"},
                          {"Inc.", "Incorporated"}, {"Co.", "Company"}};

const Abbrev kStates[] = {
    {"AL", "Alabama"},     {"AK", "Alaska"},        {"AZ", "Arizona"},       {"AR", "Arkansas"},
    {"CA", "California"},  {"CO", "Colorado"},      {"CT", "Connecticut"},   {"DE", "Delaware"},
    {"FL", "Florida"},     {"GA", "Georgia"},       {"HI", "Hawaii"},        {"ID", "Idaho"},
    {"IL", "Illinois"},    {"IN", "Indiana"},       {"IA", "Iowa"},          {"KS", "Kansas"},
    {"KY", "Kentucky"},    {"LA", "Louisiana"},     {"ME", "Maine"},         {"MD", "Maryland"},
    {"MA", "Massachusetts"}, {"MI", "Michigan"},    {"MN", "Minnesota"},     {"MS", "Mississippi"},
    {"MO", "Missouri"},    {"MT", "Montana"},       {"NE", "Nebraska"},      {"NV", "Nevada"},
    {"NH", "New Hampshire"}, {"NJ", "New Jersey"},  {"NM", "New Mexico"},    {"NY", "New York"},
    {"NC", "North Carolina"}, {"ND", "North Dakota"}, {"OH", "Ohio"},        {"OK", "Oklahoma"},
    {"OR", "Oregon"},      {"PA", "Pennsylvania"},  {"RI", "Rhode Island"},  {"SC", "South Carolina"},
    {"SD", "South Dakota"}, {"TN", "Tennessee"},    {"TX", "Texas"},         {"UT", "Utah"},
    {"VT", "Vermont"},     {"VA", "Virginia"},      {"WA", "Washington"},    {"WV", "West Virginia"},
    {"WI", "Wisconsin"},   {"WY", "Wyoming"},       {"DC", "D C"}};


/// Splits on spaces, keeping the spaces as their own tokens.
std::vector<std::string> tokens(std::string_view s) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < s.size()) {
        bool sp = std::isspace(static_cast<unsigned char>(s[i]));
        std::size_t j = i;
        while (j < s.size() && bool(std::isspace(static_cast<unsigned char>(s[j]))) == sp) ++j;
        out.emplace_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}

std::int64_t to_int(std::string_view d) {
    std::int64_t n = 0;
    for (char c : d)
        if (std::isdigit(static_cast<unsigned char>(c))) {
            if (n > 99'999'999'999LL) return -1;
            n = n * 10 + (c - '0');
        }
    return n;
}

bool all_digits(std::string_view s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); });
}

/// "1,250" or "1250" -> 1250; -1 when it isn't a plain number.
std::int64_t plain_number(std::string_view s) {
    if (s.empty() || !std::isdigit(static_cast<unsigned char>(s[0]))) return -1;
    std::size_t groups = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == ',') {
            // a thousands comma has exactly three digits after it
            if (i + 4 > s.size() || !all_digits(s.substr(i + 1, 3)) || (i + 4 < s.size() && s[i + 4] != ',')) return -1;
            ++groups;
        } else if (!std::isdigit(static_cast<unsigned char>(c))) {
            return -1;
        }
    }
    (void)groups;
    return to_int(s);
}

/// The word with its leading and trailing punctuation split off.
struct Core {
    std::string lead, core, tail;
};
Core split_punct(const std::string& w) {
    Core c;
    std::size_t a = 0, b = w.size();
    while (a < b && std::string_view("(\"'").find(w[a]) != std::string_view::npos) ++a;
    while (b > a && std::string_view(".,;:!?)\"'").find(w[b - 1]) != std::string_view::npos) --b;
    c.lead = w.substr(0, a);
    c.core = w.substr(a, b - a);
    c.tail = w.substr(b);
    return c;
}

std::string money(std::string_view core) {
    // $1,250.50 / $5 / $3.99
    std::string_view v = core.substr(1);
    std::string_view whole = v, cents;
    if (auto dot = v.find('.'); dot != std::string_view::npos) {
        whole = v.substr(0, dot);
        cents = v.substr(dot + 1);
        if (cents.size() != 2 || !all_digits(cents)) return {};
    }
    std::int64_t d = plain_number(whole);
    if (d < 0) return {};
    std::string s = number_words(d) + (d == 1 ? " dollar" : " dollars");
    if (!cents.empty() && to_int(cents) > 0) {
        std::int64_t c = to_int(cents);
        s += " and " + number_words(c) + (c == 1 ? " cent" : " cents");
    }
    return s;
}

std::string clock(std::string_view core, std::string_view ampm) {
    auto colon = core.find(':');
    std::string_view hs = core.substr(0, colon), ms = colon == std::string_view::npos ? "" : core.substr(colon + 1);
    if (!all_digits(hs) || hs.size() > 2 || (!ms.empty() && (ms.size() != 2 || !all_digits(ms)))) return {};
    int h = int(to_int(hs)), m = ms.empty() ? 0 : int(to_int(ms));
    if (h > 23 || m > 59) return {};
    std::string s = number_words(h);
    if (m > 0) s += m < 10 ? std::string(" oh ") + kOnes[m] : " " + number_words(m);
    else if (ampm.empty()) s += " o'clock";
    if (!ampm.empty()) s += ampm[0] == 'a' || ampm[0] == 'A' ? " A M" : " P M";
    return s;
}

bool is_ampm(std::string_view w) {
    std::string l;
    for (char c : w)
        if (c != '.') l += char(std::tolower(static_cast<unsigned char>(c)));
    return l == "am" || l == "pm";
}

bool is_phone(std::string_view s) {
    // 555-0123, 555-555-0123, (555) 555-0123, 555.555.0123, 1-800-555-0123
    int digits = 0;
    for (char c : s) {
        if (std::isdigit(static_cast<unsigned char>(c))) ++digits;
        else if (c != '-' && c != '.' && c != '(' && c != ')') return false;
    }
    return (digits == 7 || digits == 10 || digits == 11) &&
           s.find_first_of("-.)") != std::string_view::npos;
}

std::string phone(std::string_view s) {
    // read in groups, one digit at a time, with a short pause between groups
    std::string out, group;
    auto flush = [&] {
        if (group.empty()) return;
        if (!out.empty()) out += ", ";
        out += digits_words(group);
        group.clear();
    };
    for (char c : s) {
        if (std::isdigit(static_cast<unsigned char>(c))) group += c;
        else flush();
    }
    flush();
    return out;
}

std::string web(std::string core) {
    for (const char* p : {"https://", "http://"})
        if (core.rfind(p, 0) == 0) core.erase(0, std::string_view(p).size());
    if (core.rfind("www.", 0) == 0) core.erase(0, 4);
    while (!core.empty() && core.back() == '/') core.pop_back();
    std::string out;
    for (char c : core) {
        if (c == '.') out += " dot ";
        else if (c == '/') out += " slash ";
        else if (c == '-') out += " dash ";
        else out += c;
    }
    return out;
}

bool is_web(std::string_view c) {
    if (c.rfind("http://", 0) == 0 || c.rfind("https://", 0) == 0 || c.rfind("www.", 0) == 0) return true;
    for (const char* tld : {".com", ".org", ".net", ".gov", ".edu", ".tv", ".us", ".info"}) {
        std::string_view t = tld;
        auto pos = c.rfind(t);
        if (pos != std::string_view::npos && pos > 0 && (pos + t.size() == c.size() || c[pos + t.size()] == '/'))
            return true;
    }
    return false;
}

} // namespace

std::string number_words(std::int64_t n) {
    if (n < 0) return "minus " + number_words(-n);
    if (n < 1000) return under_thousand(int(n));
    static const std::pair<std::int64_t, const char*> big[] = {
        {1'000'000'000LL, "billion"}, {1'000'000LL, "million"}, {1000, "thousand"}};
    std::string s;
    for (const auto& [unit, word] : big) {
        if (n >= unit) {
            if (!s.empty()) s += ' ';
            s += number_words(n / unit) + " " + word;
            n %= unit;
        }
    }
    if (n > 0) s += " " + under_thousand(int(n));
    return s;
}

std::string speakable(std::string_view in) {
    // "(555) 555-0123" is one phone number: close it up first
    std::string text;
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '(' && i + 5 < in.size() && all_digits(in.substr(i + 1, 3)) && in[i + 4] == ')' && in[i + 5] == ' ' &&
            i + 6 < in.size() && std::isdigit(static_cast<unsigned char>(in[i + 6]))) {
            text += std::string(in.substr(i + 1, 3)) + "-";
            i += 5;
            continue;
        }
        text += in[i];
    }
    auto toks = tokens(text);
    std::string out;
    for (std::size_t i = 0; i < toks.size(); ++i) {
        const std::string& t = toks[i];
        if (t.empty() || std::isspace(static_cast<unsigned char>(t[0]))) {
            out += t;
            continue;
        }
        // the next word, skipping the space
        const std::string* next = i + 2 < toks.size() ? &toks[i + 2] : nullptr;
        Core c = split_punct(t);
        std::string said;

        if (c.core.empty()) {
            out += t;
            continue;
        }
        // two-letter state after a comma: "Anytown, VA"
        if (c.core.size() == 2 && std::isupper(static_cast<unsigned char>(c.core[0])) && !out.empty()) {
            std::size_t k = out.find_last_not_of(' ');
            if (k != std::string::npos && out[k] == ',')
                for (const auto& st : kStates)
                    if (c.core == st.from) said = st.to;
        }
        if (said.empty())
            for (const auto& a : kStreet)
                if (t == a.from || c.core + (c.tail.empty() ? "" : std::string(1, c.tail[0])) == a.from) {
                    said = a.to;
                    // the period was part of the abbreviation
                    if (!c.tail.empty() && c.tail[0] == '.') c.tail.erase(0, 1);
                    break;
                }
        if (said.empty() && c.core[0] == '$') said = money(c.core);
        if (said.empty() && c.core.back() == '%') {
            std::string_view num = std::string_view(c.core).substr(0, c.core.size() - 1);
            auto dot = num.find('.');
            if (dot == std::string_view::npos && plain_number(num) >= 0)
                said = number_words(plain_number(num)) + " percent";
            else if (dot != std::string_view::npos && all_digits(num.substr(0, dot)) && all_digits(num.substr(dot + 1)))
                said = number_words(to_int(num.substr(0, dot))) + " point " + digits_words(num.substr(dot + 1)) + " percent";
        }
        if (said.empty() && is_phone(c.core)) said = phone(c.core);
        if (said.empty() && is_web(c.core)) said = web(c.core);
        if (said.empty() && std::isdigit(static_cast<unsigned char>(c.core[0]))) {
            std::string core = c.core;
            // "5pm", "10:30am"
            std::string ampm;
            if (core.size() > 2 && is_ampm(core.substr(core.size() - 2))) {
                ampm = core.substr(core.size() - 2);
                core.erase(core.size() - 2);
            }
            bool next_ampm = next && is_ampm(split_punct(*next).core);
            if (core.find(':') != std::string::npos || !ampm.empty() || next_ampm) {
                std::string ap = !ampm.empty() ? ampm : next_ampm ? split_punct(*next).core : std::string();
                said = clock(core, ap);
                if (!said.empty() && next_ampm && ampm.empty()) {
                    // the "PM" is said here; keep its punctuation
                    c.tail += split_punct(*next).tail;
                    i += 2;
                }
            }
            if (said.empty()) {
                // 1st, 22nd, 3rd, 4th
                std::size_t k = 0;
                while (k < core.size() && std::isdigit(static_cast<unsigned char>(core[k]))) ++k;
                std::string suf = core.substr(k);
                for (auto& ch : suf) ch = char(std::tolower(static_cast<unsigned char>(ch)));
                if (k > 0 && k <= 6 && (suf == "st" || suf == "nd" || suf == "rd" || suf == "th"))
                    said = ordinal_words(to_int(core.substr(0, k)));
                else if (core.size() == 4 && all_digits(core) && to_int(core) >= 1900 && to_int(core) <= 2099)
                    said = year_words(int(to_int(core)));
                else if (plain_number(core) >= 0)
                    said = number_words(plain_number(core));
            }
        }
        if (said.empty()) out += t;
        else out += c.lead + said + c.tail;
    }
    return out;
}

// --- timing ------------------------------------------------------------------------

std::vector<double> scene_times(const Script& s, double total, const std::vector<double>& voice) {
    const std::size_t n = s.scenes.size();
    std::vector<double> t(n, 0);
    if (n == 0) return t;
    constexpr double breath = 0.5;
    // the floor of each scene: its voice and a breath, or the minimum
    std::vector<double> floor(n, Limits::min_scene);
    for (std::size_t i = 0; i < n && i < voice.size(); ++i)
        if (voice[i] > 0) floor[i] = std::max(floor[i], voice[i] + breath);
    double need = std::accumulate(floor.begin(), floor.end(), 0.0);
    if (need >= total) {
        // too much to say: squeeze evenly (the caller warns)
        for (std::size_t i = 0; i < n; ++i) t[i] = floor[i] * total / need;
        return t;
    }
    // what is left goes by words (at least one each), with the last scene
    // getting a little extra to hold the close
    std::vector<double> w(n);
    for (std::size_t i = 0; i < n; ++i) w[i] = 1.0 + count_words(s.scenes[i].narration) + count_words(s.scenes[i].headline) * 0.3;
    w[n - 1] += 2;
    double wsum = std::accumulate(w.begin(), w.end(), 0.0);
    double spare = total - need;
    for (std::size_t i = 0; i < n; ++i) t[i] = floor[i] + spare * w[i] / wsum;
    return t;
}

} // namespace playplay::spot
