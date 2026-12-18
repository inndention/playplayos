// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The rundown: see playout.hpp.
#include "playplay/sched/playout.hpp"

#include <algorithm>
#include <cstdio>

namespace playplay::sched {

void Rundown::load_schedule(std::vector<RunItem> items) {
    std::vector<RunItem> keep;
    for (auto& it : next_)
        if (it.manual)
            keep.push_back(std::move(it));
    for (auto& it : items)
        if (it.length > 0)
            keep.push_back(std::move(it));
    next_ = std::move(keep);
}

bool Rundown::append(RunItem it) {
    if (it.length <= 0)
        return false;
    next_.push_back(std::move(it));
    return true;
}

void Rundown::set_upcoming(std::vector<RunItem> items) {
    next_.clear();
    for (auto& it : items)
        if (it.length > 0)
            next_.push_back(std::move(it));
}

bool Rundown::join(RunItem it, std::int64_t started, std::int64_t now) {
    if (it.length <= 0 || started + it.length <= now)
        return false;
    end_current(now, "replaced");
    cur_ = std::move(it);
    on_ = true;
    start_ = started;
    held_ms_ = 0;
    held_at_ = 0;
    state_ = RunState::Playing;
    ++serial_;
    return true;
}

bool Rundown::insert_next(RunItem it) {
    if (it.length <= 0)
        return false;
    next_.insert(next_.begin(), std::move(it));
    return true;
}

bool Rundown::remove(std::size_t i) {
    if (i >= next_.size())
        return false;
    next_.erase(next_.begin() + std::ptrdiff_t(i));
    return true;
}

bool Rundown::move(std::size_t from, std::size_t to) {
    if (from >= next_.size() || to >= next_.size())
        return false;
    if (from == to)
        return true;
    RunItem it = std::move(next_[from]);
    next_.erase(next_.begin() + std::ptrdiff_t(from));
    next_.insert(next_.begin() + std::ptrdiff_t(to), std::move(it));
    return true;
}

Ms Rundown::position(std::int64_t now) const noexcept {
    if (!on_)
        return 0;
    const std::int64_t until = state_ == RunState::Held ? held_at_ : now;
    return std::clamp<Ms>(until - start_ - held_ms_, 0, cur_.length);
}

Ms Rundown::remaining(std::int64_t now) const noexcept { return on_ ? cur_.length - position(now) : 0; }

Ms Rundown::queued() const noexcept {
    Ms t = 0;
    for (const auto& it : next_)
        t += it.length;
    return t;
}

std::vector<std::int64_t> Rundown::due(std::int64_t now) const {
    std::vector<std::int64_t> out;
    std::int64_t t = now + remaining(now);
    for (const auto& it : next_) {
        out.push_back(t);
        t += it.length;
    }
    return out;
}

void Rundown::end_current(std::int64_t now, const char* how) {
    if (!on_)
        return;
    AsRun a;
    a.start = start_;
    a.played = position(now);
    a.id = cur_.id;
    a.title = cur_.title;
    a.category = cur_.category;
    a.how = how;
    a.manual = cur_.manual;
    asrun_.push_back(std::move(a));
    on_ = false;
}

bool Rundown::start_next(std::int64_t now) {
    if (next_.empty()) {
        state_ = RunState::Stopped;
        ++serial_;
        return false;
    }
    cur_ = std::move(next_.front());
    next_.erase(next_.begin());
    on_ = true;
    start_ = now;
    held_ms_ = 0;
    held_at_ = 0;
    state_ = RunState::Playing;
    ++serial_;
    return true;
}

bool Rundown::take(std::int64_t now) {
    if (next_.empty())
        return false;
    end_current(now, "taken");
    return start_next(now);
}

bool Rundown::skip_next(std::int64_t) {
    if (next_.empty())
        return false;
    next_.erase(next_.begin());
    return true;
}

bool Rundown::skip(std::int64_t now) {
    if (!on_)
        return take(now);
    end_current(now, "skipped");
    start_next(now);
    return true;
}

bool Rundown::hold(std::int64_t now) {
    if (!on_ || state_ != RunState::Playing)
        return false;
    state_ = RunState::Held;
    held_at_ = now;
    ++serial_;
    return true;
}

bool Rundown::resume(std::int64_t now) {
    if (!on_ || state_ != RunState::Held)
        return false;
    held_ms_ += now - held_at_;
    held_at_ = 0;
    state_ = RunState::Playing;
    ++serial_;
    return true;
}

void Rundown::stop(std::int64_t now) {
    if (on_ && state_ == RunState::Held)
        resume(now);
    end_current(now, "stopped");
    state_ = RunState::Stopped;
    ++serial_;
}

bool Rundown::tick(std::int64_t now) {
    if (!on_ || state_ != RunState::Playing)
        return false;
    bool changed = false;
    // Catch up item by item, so a late tick still logs each one that ended
    // and the next starts on the exact millisecond the last one ended.
    for (int guard = 0; on_ && state_ == RunState::Playing && guard < 1000; ++guard) {
        const std::int64_t end = start_ + held_ms_ + cur_.length;
        if (now < end)
            break;
        end_current(end, "played");
        start_next(end);
        changed = true;
    }
    return changed;
}

std::vector<AsRun> Rundown::take_asrun() {
    std::vector<AsRun> out;
    out.swap(asrun_);
    return out;
}

std::vector<RunItem> run_items(const Hour& h, std::int64_t hour_start, std::int64_t from) {
    std::vector<RunItem> out;
    for (const auto& it : h.items) {
        if (!it.asset || it.length <= 0)
            continue;
        const std::int64_t s = hour_start + it.start, e = s + it.length;
        if (e <= from)
            continue;
        RunItem r;
        r.id = it.asset->id;
        r.title = it.asset->title;
        r.category = it.asset->category;
        r.file = it.asset->file;
        r.planned = s;
        r.length = it.length;
        if (s < from) { // already running: start where it would be now
            r.in = from - s;
            r.length = e - from;
        }
        out.push_back(std::move(r));
    }
    return out;
}

namespace {
std::string csv_field(const std::string& s) {
    if (s.find_first_of(",\"\r\n") == std::string::npos)
        return s;
    std::string o = "\"";
    for (char c : s) {
        if (c == '"')
            o += '"';
        o += (c == '\r' || c == '\n') ? ' ' : c;
    }
    return o + "\"";
}
} // namespace

std::string asrun_csv(const AsRun& a) {
    const std::int64_t secs = a.start >= 0 ? a.start / 1000 : (a.start - 999) / 1000;
    const std::int64_t day = secs >= 0 ? secs / 86400 : (secs - 86399) / 86400;
    const std::int64_t sod = secs - day * 86400;
    const Date d = civil_from_days(day);
    char t[40];
    std::snprintf(t, sizeof t, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", d.year, d.month, d.day, int(sod / 3600),
                  int(sod / 60 % 60), int(sod % 60), int(((a.start % 1000) + 1000) % 1000));
    char p[24];
    std::snprintf(p, sizeof p, "%.3f", double(a.played) / 1000.0);
    return std::string(t) + "," + p + "," + csv_field(a.id) + "," + csv_field(a.title) + "," +
           csv_field(a.category) + "," + csv_field(a.how) + "," + (a.manual ? "manual" : "schedule");
}

} // namespace playplay::sched
