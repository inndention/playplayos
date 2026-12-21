// SPDX-License-Identifier: GPL-3.0-or-later
#include "playplay/edit/srt.hpp"

#include <algorithm>
#include <cctype>
#include <optional>

namespace playplay::edit {
namespace {

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

/// HH:MM:SS,mmm (or with a dot); hours may have more digits.
std::optional<Us> read_time(std::string_view s) {
    s = trim(s);
    long long part[4] = {0, 0, 0, 0};
    int at = 0;
    int digits = 0;
    int ms_digits = 0;
    for (char ch : s) {
        if (ch >= '0' && ch <= '9') {
            if (at == 3 && ++ms_digits > 3) continue; // finer than ms: ignore
            if (at < 3 && ++digits > 9) return std::nullopt;
            part[at] = part[at] * 10 + (ch - '0');
        } else if (ch == ':' && at < 2) {
            if (digits == 0) return std::nullopt;
            ++at;
            digits = 0;
        } else if ((ch == ',' || ch == '.') && at == 2) {
            if (digits == 0) return std::nullopt;
            ++at;
        } else {
            return std::nullopt;
        }
    }
    if (at != 3 || ms_digits == 0 || part[1] > 59 || part[2] > 59) return std::nullopt;
    long long ms = part[3];
    for (int i = ms_digits; i < 3; ++i) ms *= 10;
    return ((part[0] * 60 + part[1]) * 60 + part[2]) * kSecond + ms * 1000;
}

std::string clean(std::string_view line) {
    std::string out;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (ch == '<' || ch == '{') {
            const char close = ch == '<' ? '>' : '}';
            const std::size_t e = line.find(close, i);
            if (e != std::string_view::npos && e - i < 40) {
                i = e;
                continue;
            }
        }
        out += ch;
    }
    return out;
}

} // namespace

std::vector<Cue> parse_srt(std::string_view text) {
    if (text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);
    std::vector<std::string_view> lines;
    while (!text.empty()) {
        const std::size_t e = text.find('\n');
        std::string_view l = text.substr(0, e);
        if (!l.empty() && l.back() == '\r') l.remove_suffix(1);
        lines.push_back(l);
        if (e == std::string_view::npos) break;
        text.remove_prefix(e + 1);
    }
    std::vector<Cue> cues;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::size_t arrow = lines[i].find("-->");
        if (arrow == std::string_view::npos) continue;
        const auto a = read_time(lines[i].substr(0, arrow));
        // Anything after the end time (position hints) is ignored.
        std::string_view rest = trim(lines[i].substr(arrow + 3));
        rest = rest.substr(0, rest.find(' '));
        const auto b = read_time(rest);
        std::string words;
        std::size_t j = i + 1;
        for (; j < lines.size() && !trim(lines[j]).empty(); ++j) {
            if (lines[j].find("-->") != std::string_view::npos) break;
            const std::string c = clean(trim(lines[j]));
            const std::string_view t = trim(c);
            if (t.empty()) continue;
            if (!words.empty()) words += ' ';
            words += t;
        }
        i = j - 1;
        if (!a || !b || *b <= *a || words.empty()) continue;
        cues.push_back({*a, *b, std::move(words)});
    }
    std::stable_sort(cues.begin(), cues.end(), [](const Cue& x, const Cue& y) { return x.start < y.start; });
    return cues;
}

} // namespace playplay::edit
