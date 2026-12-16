// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "spot_lab.hpp"
#include "playplay/core/tiers.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <thread>

namespace playplay::console::detail {

namespace fs = std::filesystem;

namespace {

std::string default_root() {
    if (const char* h = std::getenv("HOME"); h && *h)
        return std::string(h) + "/PlayPlay/Spots";
    return "/tmp/playplay-spots";
}

std::string default_key_file() {
    if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x)
        return std::string(x) + "/playplay/ai-keys";
    if (const char* h = std::getenv("HOME"); h && *h)
        return std::string(h) + "/.config/playplay/ai-keys";
    return {};
}

std::string trim(std::string s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
        s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t'))
        s.pop_back();
    return s;
}

std::string folder_for(const std::string& root, const std::string& name) {
    const std::string s = sp::slug(name);
    return root + "/" + (s.empty() ? std::string("untitled") : s);
}

std::string operator_name() {
    if (const char* u = std::getenv("USER"); u && *u)
        return u;
    return "operator";
}

} // namespace

struct SpotLab::Run {
    std::mutex m;
    bool running = false;
    bool ready = false;
    std::optional<sp::Job> result;
    std::string what;
    bool ok = false;
};

SpotLab::SpotLab(std::string root, std::string key_file)
    : root_(root.empty() ? default_root() : std::move(root)),
      key_file_(key_file.empty() ? default_key_file() : std::move(key_file)),
      job_(folder_for(root_, {})), run_(std::make_shared<Run>()) {
    // Open the newest saved spot, so the window comes back where it was.
    const auto names = saved();
    if (!names.empty() && open(names.front()))
        return;
    sp::Brief b;
    job_ = sp::Job(folder_for(root_, {}), b);
}

std::vector<std::string> SpotLab::saved() const {
    std::vector<std::pair<fs::file_time_type, std::string>> found;
    std::error_code ec;
    for (fs::directory_iterator it(root_, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_directory(ec))
            continue;
        const fs::path j = it->path() / "job.json";
        std::error_code e2;
        if (!fs::exists(j, e2))
            continue;
        found.emplace_back(fs::last_write_time(j, e2), it->path().filename().string());
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first > b.first : a.second < b.second;
    });
    std::vector<std::string> out;
    for (auto& f : found)
        out.push_back(std::move(f.second));
    return out;
}

bool SpotLab::open(const std::string& name) {
    if (busy()) {
        status = "Wait for the spot being made to finish first";
        return false;
    }
    std::string why;
    auto j = sp::Job::open(root_ + "/" + name, &why);
    if (!j) {
        status = "Couldn't open " + name + ": " + why;
        return false;
    }
    job_ = std::move(*j);
    thumbs_.clear();
    status = "Opened " + (job_.brief().name.empty() ? name : job_.brief().name);
    return true;
}

void SpotLab::open_next() {
    const auto names = saved();
    if (names.empty()) {
        status = "No saved spots yet";
        return;
    }
    // saved() is newest first; step through it in that order.
    const std::string cur = fs::path(job_.folder()).filename().string();
    auto it = std::find(names.begin(), names.end(), cur);
    const std::size_t at = it == names.end() ? 0 : std::size_t(it - names.begin() + 1) % names.size();
    open(names[at]);
}

void SpotLab::new_spot() {
    if (busy()) {
        status = "Wait for the spot being made to finish first";
        return;
    }
    sp::Brief b;
    b.mood = job_.brief().mood;
    b.aspect = job_.brief().aspect;
    b.seconds = job_.brief().seconds;
    job_ = sp::Job(folder_for(root_, {}), b);
    thumbs_.clear();
    status = "New spot: type a name and a headline";
}

sp::Brief SpotLab::from_form(sp::Brief b, const std::string& name, const std::string& headline,
                             const std::string& points, const std::string& action, const std::string& contact) {
    b.name = trim(name);
    b.headline = trim(headline);
    b.action = trim(action);
    b.contact = trim(contact);
    b.points.clear();
    std::size_t at = 0;
    while (at <= points.size()) {
        std::size_t semi = points.find(';', at);
        if (semi == std::string::npos)
            semi = points.size();
        std::string p = trim(points.substr(at, semi - at));
        if (!p.empty())
            b.points.push_back(std::move(p));
        at = semi + 1;
    }
    return b;
}

std::string SpotLab::points_text(const sp::Brief& b) {
    std::string out;
    for (const std::string& p : b.points) {
        if (!out.empty())
            out += "; ";
        out += p;
    }
    return out;
}

bool SpotLab::edit_brief(const sp::Brief& b) {
    if (busy()) {
        status = "Wait for the spot being made to finish first";
        return false;
    }
    const std::string want = folder_for(root_, b.name);
    if (!b.name.empty() && want != job_.folder()) {
        // A new name: a folder of its own. A saved spot of that name opens
        // with the new brief on it.
        std::optional<sp::Job> there = sp::Job::open(want);
        sp::Job j = there ? std::move(*there) : sp::Job(want, b);
        j.set_brief(b);
        job_ = std::move(j);
        thumbs_.clear();
    } else {
        job_.set_brief(b);
    }
    if (!b.name.empty()) {
        std::string err;
        if (!job_.save(&err)) {
            status = "Couldn't save the spot: " + err;
            return false;
        }
    }
    const auto problems = sp::validate(b);
    status = problems.empty() ? "Brief saved. Make it when ready" : "To make it: " + problems.front();
    return true;
}

void SpotLab::run(std::optional<sp::Stage> s) {
    if (busy()) {
        status = "Already making it";
        return;
    }
    if (job_.brief().name.empty()) {
        status = "Give the spot a name first";
        return;
    }
    auto r = run_;
    {
        std::lock_guard<std::mutex> l(r->m);
        r->running = true;
        r->ready = false;
        r->result.reset();
        r->what = s ? sp::stage_label(*s) : std::string("the whole spot");
    }
    status = "Making " + r->what + "...";
    sp::Job copy = job_;
    const bool model = job_.brief().writer == "model";
    std::optional<edit::ai::Harness> h;
    if (model)
        h.emplace(edit::ai::Settings::from_env(key_file_));
    // Detached: a run that ends after the window closes is dropped.
    std::thread([r, copy = std::move(copy), h = std::move(h), s]() mutable {
        playplay::core::set_thread_tier(playplay::core::Tier::Work);
        const edit::ai::Harness* hp = h ? &*h : nullptr;
        const bool ok = s ? copy.run(*s, hp) : copy.run_all(hp);
        std::lock_guard<std::mutex> l(r->m);
        r->result = std::move(copy);
        r->ok = ok;
        r->running = false;
        r->ready = true;
    }).detach();
}

bool SpotLab::busy() const {
    std::lock_guard<std::mutex> l(run_->m);
    return run_->running;
}

bool SpotLab::poll() {
    std::optional<sp::Job> got;
    bool ok = false;
    std::string what;
    {
        std::lock_guard<std::mutex> l(run_->m);
        if (!run_->ready)
            return false;
        run_->ready = false;
        got = std::move(run_->result);
        run_->result.reset();
        ok = run_->ok;
        what = run_->what;
    }
    if (!got || got->folder() != job_.folder())
        return false; // the operator moved to another spot meanwhile
    job_ = std::move(*got);
    if (ok) {
        status = "Made " + what;
        say_state();
    } else {
        status = "Stopped while making " + what;
        for (int i = 0; i < sp::kStageCount; ++i) {
            const sp::StageInfo in = job_.info(sp::Stage(i));
            if (in.state == sp::State::Failed || in.state == sp::State::Blocked) {
                status += ": " + std::string(sp::stage_label(sp::Stage(i))) + ", " + in.note;
                break;
            }
        }
    }
    return true;
}

void SpotLab::wait() {
    for (int i = 0; i < 6000 && busy(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    poll();
}

void SpotLab::say_state() {
    const sp::StageInfo rv = job_.info(sp::Stage::Review);
    if (rv.state == sp::State::Waiting)
        status += ". Look it over, then Approve or Changes";
}

void SpotLab::approve() {
    if (busy()) {
        status = "Wait for the spot being made to finish first";
        return;
    }
    if (job_.info(sp::Stage::Finish).state != sp::State::Done) {
        status = "Make the spot before approving it";
        return;
    }
    status = job_.approve(operator_name()) ? "Approved. Add it to the schedule when ready" : "Can't approve it yet";
}

void SpotLab::ask_changes() {
    if (busy()) {
        status = "Wait for the spot being made to finish first";
        return;
    }
    job_.ask_changes("asked for in Spot Lab");
    status = "Marked for changes: change the brief or open it in Star Edit";
}

bool SpotLab::air(sched::Schedule& sc) {
    std::string err;
    if (!job_.air(sc, &err)) {
        status = "Not added to the schedule: " + err;
        return false;
    }
    status = "Added to the schedule's library as " + job_.asset_id() + " (save the schedule to keep it)";
    return true;
}

gfx::Image& SpotLab::thumb(int i) {
    const std::string p = job_.scene_path(i);
    Thumb& t = thumbs_[p];
    std::error_code ec;
    const auto when = fs::last_write_time(p, ec);
    // The file clock's epoch can be after today, so a stamp may be
    // negative; a missing file is told apart by the error alone.
    const std::int64_t stamp = std::int64_t(when.time_since_epoch().count());
    if (!t.loaded || bool(ec) != t.missing || stamp != t.stamp) {
        t.loaded = true;
        t.missing = bool(ec);
        t.stamp = stamp;
        t.img = ec ? gfx::Image{} : gfx::load_png(p);
    }
    return t.img;
}

} // namespace playplay::console::detail
