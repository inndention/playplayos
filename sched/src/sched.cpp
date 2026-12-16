// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/sched/sched.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <set>
#include <sstream>

namespace playplay::sched {

namespace {

bool clean(std::string_view s) {
    return s.find_first_of("\t\r\n") == std::string_view::npos;
}

} // namespace

// --- Library -----------------------------------------------------------------

bool Library::add(Asset a) {
    if (a.id.empty() || a.length <= 0 || !clean(a.id) || !clean(a.title) || !clean(a.category) ||
        !clean(a.folder) || !clean(a.file))
        return false;
    for (auto& x : assets_)
        if (x.id == a.id) {
            x = std::move(a);
            return true;
        }
    assets_.push_back(std::move(a));
    return true;
}

bool Library::set_file(std::string_view id, std::string file) {
    if (!clean(file))
        return false;
    for (auto& a : assets_)
        if (a.id == id) {
            a.file = std::move(file);
            return true;
        }
    return false;
}

const Asset* Library::find(std::string_view id) const {
    for (const auto& a : assets_)
        if (a.id == id)
            return &a;
    return nullptr;
}

std::vector<std::string> Library::categories() const {
    std::set<std::string> s;
    for (const auto& a : assets_)
        if (!a.category.empty())
            s.insert(a.category);
    return {s.begin(), s.end()};
}

std::vector<std::string> Library::folders() const {
    std::set<std::string> s;
    for (const auto& a : assets_)
        if (!a.folder.empty())
            s.insert(a.folder);
    return {s.begin(), s.end()};
}

// --- Dates -------------------------------------------------------------------

// Howard Hinnant's civil calendar algorithms.
std::int64_t days_from_civil(Date d) noexcept {
    const std::int64_t y = d.year - (d.month <= 2 ? 1 : 0);
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const std::int64_t yoe = y - era * 400;
    const std::int64_t mp = (d.month + 9) % 12;
    const std::int64_t doy = (153 * mp + 2) / 5 + d.day - 1;
    const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

Date civil_from_days(std::int64_t z) noexcept {
    z += 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const std::int64_t doe = z - era * 146097;
    const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const std::int64_t mp = (5 * doy + 2) / 153;
    const int day = int(doy - (153 * mp + 2) / 5 + 1);
    const int month = int(mp < 10 ? mp + 3 : mp - 9);
    const std::int64_t year = yoe + era * 400 + (month <= 2 ? 1 : 0);
    return {int(year), month, day};
}

int weekday(Date d) noexcept {
    // 1970-01-01 was a Thursday (3 when Monday is 0).
    const std::int64_t z = days_from_civil(d);
    return int(((z + 3) % 7 + 7) % 7);
}

std::string to_string(Date d) {
    char b[16];
    std::snprintf(b, sizeof b, "%04d-%02d-%02d", d.year, d.month, d.day);
    return b;
}

std::optional<Date> parse_date(std::string_view s) {
    if (s.size() != 10 || s[4] != '-' || s[7] != '-')
        return std::nullopt;
    Date d;
    auto num = [&](std::size_t at, std::size_t n, int& out) {
        auto r = std::from_chars(s.data() + at, s.data() + at + n, out);
        return r.ec == std::errc{} && r.ptr == s.data() + at + n;
    };
    if (!num(0, 4, d.year) || !num(5, 2, d.month) || !num(8, 2, d.day))
        return std::nullopt;
    if (d.month < 1 || d.month > 12 || d.day < 1 || d.day > 31)
        return std::nullopt;
    if (civil_from_days(days_from_civil(d)) != d) // e.g. 31 April
        return std::nullopt;
    return d;
}

std::int64_t station_seconds(Date d, int hour) noexcept {
    return days_from_civil(d) * 86400 + std::int64_t(hour) * 3600;
}

std::string clock_text(Ms ms) {
    const std::int64_t s = (ms + 500) / 1000;
    char b[32];
    if (s >= 3600)
        std::snprintf(b, sizeof b, "%lld:%02lld:%02lld", (long long)(s / 3600), (long long)(s / 60 % 60),
                      (long long)(s % 60));
    else
        std::snprintf(b, sizeof b, "%lld:%02lld", (long long)(s / 60), (long long)(s % 60));
    return b;
}

// --- Grid --------------------------------------------------------------------

const std::string& Grid::recipe_at(Date d, int hour) const {
    static const std::string none;
    if (hour < 0 || hour > 23)
        return none;
    if (auto it = dated.find(d); it != dated.end())
        return it->second[std::size_t(hour)];
    return week[std::size_t(weekday(d))][std::size_t(hour)];
}

void Grid::copy_hour(int from_dow, int from_hour, int to_dow, int to_hour) {
    if (from_dow < 0 || from_dow > 6 || to_dow < 0 || to_dow > 6 || from_hour < 0 || from_hour > 23 ||
        to_hour < 0 || to_hour > 23)
        return;
    week[std::size_t(to_dow)][std::size_t(to_hour)] = week[std::size_t(from_dow)][std::size_t(from_hour)];
}

void Grid::copy_day(int from_dow, int to_dow) {
    if (from_dow < 0 || from_dow > 6 || to_dow < 0 || to_dow > 6)
        return;
    week[std::size_t(to_dow)] = week[std::size_t(from_dow)];
}

void Grid::autofill(const std::string& recipe) {
    for (auto& day : week)
        for (auto& h : day)
            if (h.empty())
                h = recipe;
}

std::optional<std::int64_t> Rotation::last(const std::string& id) const {
    if (auto it = last_.find(id); it != last_.end())
        return it->second;
    return std::nullopt;
}

const Recipe* Schedule::recipe(std::string_view name) const {
    if (auto it = recipes.find(std::string(name)); it != recipes.end())
        return &it->second;
    return nullptr;
}

// --- Planning ----------------------------------------------------------------

namespace {

constexpr Ms kRepeatable = 60'000;

struct Planner {
    const Recipe& r;
    const Library& lib;
    Rotation& rot;
    std::int64_t at; // the hour's start, station seconds
    const PlanOptions& opt;
    Hour& out;
    std::set<std::string> used; // in this hour
    Ms pos = 0;

    Ms left() const { return kHourMs - pos; }
    std::int64_t now() const { return at + pos / 1000; }

    bool matches(const Part& p, const Asset& a) const {
        switch (p.kind) {
        case PartKind::Category: return a.category == p.value;
        case PartKind::Folder: return a.folder == p.value;
        case PartKind::Asset: return a.id == p.value;
        }
        return false;
    }

    // Candidates that fit what is left, best first: never aired, then the
    // longest ago. Three tiers so a small pool still fills: apart by the
    // separation window and new to this hour; new to this hour; short items.
    std::vector<const Asset*> candidates(const Part& p) const {
        std::vector<const Asset*> all;
        for (const auto& a : lib.assets())
            if (matches(p, a) && a.length <= left())
                all.push_back(&a);
        std::stable_sort(all.begin(), all.end(), [&](const Asset* x, const Asset* y) {
            const auto lx = rot.last(x->id), ly = rot.last(y->id);
            if (lx.has_value() != ly.has_value())
                return !lx.has_value();
            return lx && ly && *lx < *ly;
        });
        const auto apart = [&](const Asset* a) {
            const auto l = rot.last(a->id);
            return !l || (now() - *l) * 1000 >= opt.separation;
        };
        std::vector<const Asset*> tier;
        for (auto* a : all)
            if (!used.count(a->id) && apart(a))
                tier.push_back(a);
        if (!tier.empty() || p.kind == PartKind::Asset)
            return p.kind == PartKind::Asset ? all : tier;
        for (auto* a : all)
            if (!used.count(a->id))
                tier.push_back(a);
        if (!tier.empty())
            return tier;
        // Only short items (IDs, bumpers) play twice in an hour; anything
        // longer leaves the turn short and the fill finishes the hour.
        for (auto* a : all)
            if (a->length < kRepeatable)
                tier.push_back(a);
        return tier;
    }

    // The length ladder for a part with a target.
    std::vector<const Asset*> pick_length(const std::vector<const Asset*>& c, Ms target) const {
        const Ms t = std::min(target, left());
        const Ms good = std::max<Ms>(t * 15 / 100, 20'000);
        const Ms fit = std::min(std::max<Ms>(t / 2, 120'000), t);
        const Ms hi = std::min(t + fit, left()), lo = t - fit;
        const auto dist = [&](Ms len) { return len > t ? len - t : t - len; };
        // 1. one file on the mark
        for (auto* a : c)
            if (dist(a->length) <= good && a->length <= hi)
                return {a};
        // 2. a chain that adds up to the mark
        std::vector<const Asset*> chain;
        Ms sum = 0;
        for (auto* a : c) {
            if (sum + a->length > hi)
                continue;
            chain.push_back(a);
            sum += a->length;
            if (sum >= t - good)
                break;
        }
        if (chain.size() > 1 && sum >= lo && sum <= hi)
            return chain;
        // 3. one file in the band
        for (auto* a : c)
            if (a->length >= lo && a->length <= hi)
                return {a};
        // 4. the closest there is
        const Asset* best = nullptr;
        for (auto* a : c)
            if (!best || dist(a->length) < dist(best->length))
                best = a;
        if (best)
            return {best};
        return {};
    }

    void place(const Asset* a, int part) {
        out.items.push_back({a, pos, a->length, part});
        used.insert(a->id);
        rot.mark(a->id, now());
        pos += a->length;
    }

    // Places the part's files; returns how many of its `count` it placed.
    int run_part(int i) {
        const Part& p = r.parts[std::size_t(i)];
        int placed = 0;
        for (int n = 0; n < std::max(p.count, 1); ++n) {
            const auto c = candidates(p);
            if (c.empty())
                break;
            const auto pick = p.target > 0 ? pick_length(c, p.target) : std::vector<const Asset*>{c.front()};
            if (pick.empty())
                break;
            for (auto* a : pick)
                place(a, i);
            ++placed;
        }
        return placed;
    }

    void fill() {
        if (r.fill.empty())
            return;
        const Part p{PartKind::Category, r.fill, 1, 0};
        while (left() > 0) {
            auto c = candidates(p);
            const Asset* best = nullptr;
            for (auto* a : c) // longest that fits; candidates are already in rotation order
                if (!best || a->length > best->length)
                    best = a;
            if (!best)
                break;
            place(best, -1);
        }
    }
};

} // namespace

Hour plan_hour(const Recipe& r, const Library& lib, Rotation& rot, Date d, int hour, std::int64_t at,
               const PlanOptions& opt) {
    Hour h;
    h.recipe = r.name;
    h.date = d;
    h.hour = hour;
    Planner pl{r, lib, rot, at, opt, h, {}, 0};
    if (!r.parts.empty()) {
        const int max_turns = r.cycles > 0 ? r.cycles : 500;
        // A turn that can't place its whole pattern is the last one: the
        // fill category finishes the hour instead of stray IDs and PSAs.
        for (int turn = 0; turn < max_turns && pl.left() > 0; ++turn) {
            bool any = false, whole = true;
            for (int i = 0; i < int(r.parts.size()); ++i) {
                const int placed = pl.left() > 0 ? pl.run_part(i) : 0;
                any = any || placed > 0;
                whole = whole && placed >= std::max(r.parts[std::size_t(i)].count, 1);
            }
            if (!any)
                break;
            ++h.cycles;
            if (!whole)
                break;
        }
        if (r.cycles > 0 && h.cycles < r.cycles)
            h.warnings.push_back("only " + std::to_string(h.cycles) + " of " + std::to_string(r.cycles) +
                                 " turns fit");
    }
    pl.fill();
    h.filled = pl.pos;
    h.gap = pl.left();
    if (h.gap > opt.tight_gap)
        h.warnings.push_back(clock_text(h.gap) + " left before the top of the hour");
    return h;
}

std::vector<Hour> plan_days(const Schedule& s, Rotation& rot, Date first, int days, const PlanOptions& opt) {
    std::vector<Hour> out;
    const std::int64_t base = days_from_civil(first);
    for (int day = 0; day < days; ++day) {
        const Date d = civil_from_days(base + day);
        for (int hr = 0; hr < 24; ++hr) {
            const std::string& name = s.grid.recipe_at(d, hr);
            if (const Recipe* r = s.recipe(name)) {
                out.push_back(plan_hour(*r, s.library, rot, d, hr, station_seconds(d, hr), opt));
            } else {
                Hour h;
                h.recipe = name;
                h.date = d;
                h.hour = hr;
                h.gap = kHourMs;
                h.warnings.push_back(name.empty() ? "nothing scheduled" : "no recipe called " + name);
                out.push_back(std::move(h));
            }
        }
    }
    return out;
}

std::vector<GuideEntry> guide(const Schedule& s, Date first, int days) {
    std::vector<GuideEntry> out;
    std::string last_name;
    const std::int64_t base = days_from_civil(first);
    for (int day = 0; day < days; ++day) {
        const Date d = civil_from_days(base + day);
        for (int hr = 0; hr < 24; ++hr) {
            const std::string& name = s.grid.recipe_at(d, hr);
            const Recipe* r = s.recipe(name);
            if (!r) {
                last_name.clear();
                continue;
            }
            if (!out.empty() && name == last_name &&
                out.back().start + out.back().seconds == station_seconds(d, hr)) {
                out.back().seconds += 3600;
                continue;
            }
            out.push_back({station_seconds(d, hr), 3600, r->title.empty() ? r->name : r->title});
            last_name = name;
        }
    }
    return out;
}

// --- Text form ---------------------------------------------------------------

namespace {

const char* kind_name(PartKind k) {
    switch (k) {
    case PartKind::Category: return "category";
    case PartKind::Folder: return "folder";
    case PartKind::Asset: return "asset";
    }
    return "category";
}

std::vector<std::string_view> split_tabs(std::string_view line) {
    std::vector<std::string_view> f;
    std::size_t at = 0;
    while (true) {
        const auto t = line.find('\t', at);
        f.push_back(line.substr(at, t == std::string_view::npos ? std::string_view::npos : t - at));
        if (t == std::string_view::npos)
            break;
        at = t + 1;
    }
    return f;
}

template <class T> bool to_num(std::string_view s, T& out, int base = 10) {
    auto r = std::from_chars(s.data(), s.data() + s.size(), out, base);
    return r.ec == std::errc{} && r.ptr == s.data() + s.size();
}

void row(std::ostringstream& o, const std::array<std::string, 24>& hours) {
    for (const auto& h : hours)
        o << '\t' << (h.empty() ? "-" : h);
    o << '\n';
}

} // namespace

std::string save_text(const Schedule& s) {
    std::ostringstream o;
    o << "# PlayPlay OS schedule v1\n";
    for (const auto& a : s.library.assets()) {
        o << "asset\t" << a.id << '\t' << a.length << '\t' << a.category << '\t' << a.folder << '\t' << a.title
          << '\n';
        if (!a.file.empty())
            o << "file\t" << a.id << '\t' << a.file << '\n';
    }
    for (const auto& [name, r] : s.recipes) {
        char hex[8];
        std::snprintf(hex, sizeof hex, "%06X", r.colour & 0xFFFFFFu);
        o << "recipe\t" << name << '\t' << r.cycles << '\t' << r.fill << '\t' << hex << '\t' << r.title << '\n';
        for (const auto& p : r.parts)
            o << "part\t" << name << '\t' << kind_name(p.kind) << '\t' << p.value << '\t' << p.count << '\t'
              << p.target << '\n';
    }
    for (int d = 0; d < 7; ++d) {
        o << "week\t" << d;
        row(o, s.grid.week[std::size_t(d)]);
    }
    for (const auto& [date, hours] : s.grid.dated) {
        o << "dated\t" << to_string(date);
        row(o, hours);
    }
    return o.str();
}

std::optional<Schedule> load_text(std::string_view text, LoadError* err) {
    Schedule s;
    int n = 0;
    const auto fail = [&](std::string why) -> std::optional<Schedule> {
        if (err)
            *err = {n, std::move(why)};
        return std::nullopt;
    };
    const auto hours = [&](const std::vector<std::string_view>& f, std::array<std::string, 24>& out) {
        if (f.size() != 26)
            return false;
        for (std::size_t h = 0; h < 24; ++h)
            out[h] = f[h + 2] == "-" ? std::string() : std::string(f[h + 2]);
        return true;
    };
    std::size_t at = 0;
    while (at <= text.size()) {
        const auto nl = text.find('\n', at);
        std::string_view line = text.substr(at, nl == std::string_view::npos ? std::string_view::npos : nl - at);
        at = nl == std::string_view::npos ? text.size() + 1 : nl + 1;
        ++n;
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        if (line.empty() || line.front() == '#')
            continue;
        const auto f = split_tabs(line);
        if (f[0] == "asset") {
            Asset a;
            if (f.size() != 6 || !to_num(f[2], a.length))
                return fail("an asset line needs id, length, category, folder and title");
            a.id = f[1];
            a.category = f[3];
            a.folder = f[4];
            a.title = f[5];
            if (!s.library.add(std::move(a)))
                return fail("an asset needs an id and a length above zero");
        } else if (f[0] == "file") {
            if (f.size() != 3 || f[2].empty() || !s.library.set_file(f[1], std::string(f[2])))
                return fail("a file line needs an asset named above it and where its file is");
        } else if (f[0] == "recipe") {
            Recipe r;
            if (f.size() != 6 || f[1].empty() || f[1] == "-" || !to_num(f[2], r.cycles) || r.cycles < 0 ||
                !to_num(f[4], r.colour, 16))
                return fail("a recipe line needs name, cycles, fill, colour and title");
            r.name = f[1];
            r.fill = f[3];
            r.title = f[5];
            s.recipes[r.name] = std::move(r);
        } else if (f[0] == "part") {
            Part p;
            auto it = f.size() == 6 ? s.recipes.find(std::string(f[1])) : s.recipes.end();
            if (it == s.recipes.end())
                return fail("a part line needs a recipe named above it");
            if (f[2] == "category")
                p.kind = PartKind::Category;
            else if (f[2] == "folder")
                p.kind = PartKind::Folder;
            else if (f[2] == "asset")
                p.kind = PartKind::Asset;
            else
                return fail("a part is a category, folder or asset");
            p.value = f[3];
            if (!to_num(f[4], p.count) || p.count < 1 || !to_num(f[5], p.target) || p.target < 0)
                return fail("a part needs a count of 1 or more and a target length");
            it->second.parts.push_back(std::move(p));
        } else if (f[0] == "week") {
            int d = -1;
            if (f.size() < 2 || !to_num(f[1], d) || d < 0 || d > 6 || !hours(f, s.grid.week[std::size_t(d)]))
                return fail("a week line needs a weekday 0-6 and 24 recipe names");
        } else if (f[0] == "dated") {
            const auto d = f.size() >= 2 ? parse_date(f[1]) : std::nullopt;
            std::array<std::string, 24> h;
            if (!d || !hours(f, h))
                return fail("a dated line needs a YYYY-MM-DD date and 24 recipe names");
            s.grid.dated[*d] = std::move(h);
        } else {
            return fail("unknown record " + std::string(f[0]));
        }
    }
    return s;
}

// --- Demo --------------------------------------------------------------------

Schedule demo_schedule() {
    Schedule s;
    auto add = [&](std::string id, std::string title, std::string cat, std::string folder, Ms len) {
        s.library.add({std::move(id), std::move(title), std::move(cat), std::move(folder), len});
    };
    const Ms sec = 1000, min = 60 * sec;
    const int id_secs[] = {10, 15, 20, 30};
    for (int i = 0; i < 4; ++i)
        add("id-" + std::to_string(i + 1), "Station ID " + std::to_string(i + 1), "id", "ids", id_secs[i] * sec);
    const char* songs[] = {"Blue Ridge Morning", "Highway Lights", "Porch Swing", "River Town",
                           "Saturday Fair",      "Tobacco Road Rain", "County Line", "Midnight Diner",
                           "Old Mill Creek",     "Harvest Moon",   "Front Row",     "Summer Storm",
                           "Long Way Home",      "Main Street",    "Sunday Best",   "Red Clay",
                           "Back Forty",         "Northbound",     "Gravel and Gold", "First Light",
                           "Wildflower Lane",    "Steeple Bells",  "Creekside",     "Homecoming",
                           "Lantern Light",      "Morning Glory",  "Fence Row",     "Golden Hour",
                           "Hillside Choir",     "Evening Train"};
    for (int i = 0; i < 30; ++i)
        add("mv-" + std::to_string(i + 1), songs[i], "music", i % 2 ? "music/country" : "music/gospel",
            (180 + (i * 37) % 105) * sec);
    const char* shows[] = {"Around the County",  "Hometown Kitchen", "Faith and Family", "Garden Talk",
                           "High School Sports", "Classic Westerns", "Community Calendar", "Old Time Gospel",
                           "Farm Report",        "Local Legends"};
    for (int i = 0; i < 10; ++i)
        add("pg-" + std::to_string(i + 1), shows[i], "program", i % 2 ? "programs/local" : "programs/faith",
            (28 * 60 + 10 + i * 7) * sec);
    add("pg-long-1", "Saturday Feature", "feature", "programs/features", (57 * 60 + 40) * sec);
    add("pg-long-2", "Sunday Feature", "feature", "programs/features", (58 * 60 + 5) * sec);
    add("pg-long-3", "Classic Matinee", "feature", "programs/features", (56 * 60 + 50) * sec);
    for (int i = 0; i < 8; ++i)
        add("psa-" + std::to_string(i + 1), "Public service " + std::to_string(i + 1), "psa", "psa",
            (i % 2 ? 60 : 30) * sec);
    const int fill_secs[] = {15, 20, 30, 45, 60, 90, 120, 150, 180, 240, 300};
    for (int i = 0; i < 11; ++i)
        add("fill-" + std::to_string(i + 1), "Scenic " + std::to_string(i + 1), "filler", "filler",
            fill_secs[i] * sec);

    s.recipes["music"] = {"music", "Music Videos", 0x3478DC,
                          {{PartKind::Category, "id", 1, 0},
                           {PartKind::Category, "music", 3, 0},
                           {PartKind::Category, "psa", 1, 0}},
                          0, "filler"};
    s.recipes["half-hours"] = {"half-hours", "Local Programs", 0x2DA05A,
                               {{PartKind::Category, "id", 1, 0},
                                {PartKind::Category, "program", 1, 28 * min + 30 * sec},
                                {PartKind::Category, "psa", 1, 0}},
                               2, "filler"};
    s.recipes["feature"] = {"feature", "Feature Presentation", 0xA050D2,
                            {{PartKind::Category, "id", 1, 0}, {PartKind::Category, "feature", 1, 58 * min}},
                            1, "filler"};
    s.recipes["gospel"] = {"gospel", "Gospel Hour", 0xE68228,
                           {{PartKind::Category, "id", 1, 0}, {PartKind::Folder, "music/gospel", 3, 0},
                            {PartKind::Category, "psa", 1, 0}},
                           0, "filler"};

    auto& w = s.grid.week;
    for (int d = 0; d < 5; ++d) {
        auto& day = w[std::size_t(d)];
        for (int h = 0; h < 24; ++h)
            day[std::size_t(h)] = "music";
        for (int h : {6, 7, 8, 12, 18, 19})
            day[std::size_t(h)] = "half-hours";
        day[20] = day[21] = "feature";
    }
    for (int d = 5; d < 7; ++d) {
        auto& day = w[std::size_t(d)];
        for (int h = 0; h < 24; ++h)
            day[std::size_t(h)] = "music";
        for (int h = 13; h < 17; ++h)
            day[std::size_t(h)] = "feature";
    }
    for (int h = 6; h < 12; ++h)
        w[6][std::size_t(h)] = "gospel";
    return s;
}

} // namespace playplay::sched
