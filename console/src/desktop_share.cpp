// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Sharing a channel between linked boxes (docs/links.md, docs/onair.md).
//
// Mirror: this box's channel follows a linked box's. About once a second it
// reads the other box's playout.status (a read, so a Watch link is enough)
// and lines its own rundown up: the same item on air from the same point,
// held or stopped when that one is, and the same list to come. The clocks
// are lined up from the call itself: the other box's position is taken as
// true at the middle of the call, so a slow network costs at most half its
// round trip. If the other box stops answering, this box carries on with
// what it has, so a mirror is also a standby channel.
//
// Copy: a one-time copy of a linked box's list to come into this rundown,
// as items added by hand.
//
// Items are matched by library id. One this box's library doesn't have
// still runs its length, on a plain plate, and is counted as missing.
#include "playplay/console/desktop.hpp"

#include "desktop_parts.hpp"
#include "playplay/console/links.hpp"
#include "playplay/console/playout.hpp"

#include <algorithm>
#include <chrono>

namespace playplay::console {

using R = ActionResult;

namespace {

ActionParam P(std::string name, std::string type, std::string help, bool required = false,
              std::vector<std::string> choices = {}) {
    return ActionParam{std::move(name), std::move(type), std::move(help), required, std::move(choices)};
}

std::int64_t wall_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

constexpr std::int64_t kSharePollMs = 1000;   // how often a mirror reads the other box
constexpr std::int64_t kShareRetryMs = 5000;  // after a failed read
constexpr std::int64_t kShareStaleMs = 10000; // no good read for this long: say so

sched::RunState run_state(const std::string& s) {
    return s == "playing" ? sched::RunState::Playing : s == "held" ? sched::RunState::Held : sched::RunState::Stopped;
}

} // namespace

sched::RunItem Desktop::share_item(const json::Value& row, int* missing) const {
    sched::RunItem it;
    it.id = row["id"].str();
    it.length = row["length_ms"].as_int(0);
    if (const sched::Asset* a = sc_->s.library.find(it.id)) {
        it.title = a->title;
        it.category = a->category;
        it.file = a->file;
    } else {
        // Not in this box's library: it still runs its length, on a plate.
        it.title = row["title"].str();
        it.category = row["category"].str();
        if (missing)
            ++*missing;
    }
    return it;
}

void Desktop::share_setup() {
    if (!po_ || set_.playout_mirror.empty())
        return;
    LinkTarget t;
    if (link_book_ && link_book_->find_target(set_.playout_mirror, t)) {
        share_box_ = set_.playout_mirror;
        share_note_ = "waiting for " + share_box_;
        po_->set_follow(false);
    }
}

void Desktop::share_stop(const std::string& why) {
    if (share_box_.empty())
        return;
    alert("info", "Stopped mirroring " + share_box_ + (why.empty() ? std::string(".") : ": " + why + "."), "on air");
    share_box_.clear();
    share_note_.clear();
    share_job_ = 0;
    set_.playout_mirror.clear();
    save_settings();
}

std::string Desktop::share_start(const std::string& box) {
    if (!po_)
        return "the playout channel isn't running on this console";
    LinkTarget t;
    if (!link_book_ || !link_book_->find_target(box, t))
        return "this box isn't linked to " + box + " (links.list shows the boxes it can use)";
    share_box_ = t.name;
    share_note_ = "waiting for " + share_box_;
    share_job_ = 0;
    share_next_ms_ = 0;
    share_last_ok_ms_ = wall_ms();
    po_->set_follow(false);
    set_.playout_follow = false;
    set_.playout_mirror = share_box_;
    save_settings();
    return {};
}

void Desktop::share_tick(std::int64_t now_ms) {
    if (share_box_.empty() || !link_jobs_ || share_job_ || now_ms < share_next_ms_)
        return;
    share_job_ = link_jobs_->call(share_box_, "playout.status", json::Value::object(), true);
    share_next_ms_ = now_ms + kSharePollMs;
    if (share_last_ok_ms_ && now_ms - share_last_ok_ms_ > kShareStaleMs)
        share_note_ = "no answer from " + share_box_ + " for " + std::to_string((now_ms - share_last_ok_ms_) / 1000) +
                      " s; carrying on with what is here";
}

bool Desktop::share_done(std::uint64_t job, const ActionResult& r, std::int64_t sent_ms, std::int64_t answered_ms) {
    if (job && job == share_job_) {
        share_job_ = 0;
        if (!r.ok || !po_) {
            share_next_ms_ = wall_ms() + kShareRetryMs;
            if (!r.ok)
                share_note_ = "can't read " + share_box_ + ": " + r.error;
            return true;
        }
        const json::Value& v = r.value;
        MirrorState m;
        m.state = run_state(v["state"].str());
        int missing = 0;
        if (const json::Value* on = v.find("on_air"); on && on->is_object()) {
            m.on_air = share_item(*on, &missing);
            m.position = on->find("position_ms") ? (*on)["position_ms"].as_int(0) : 0;
        }
        // The other box's position held at the middle of the call.
        m.at = sent_ms && answered_ms >= sent_ms ? sent_ms + (answered_ms - sent_ms) / 2 : wall_ms();
        for (const json::Value& row : v["next"].items())
            m.next.push_back(share_item(row, &missing));
        const bool restarted = po_->mirror(m);
        share_last_ok_ms_ = wall_ms();
        share_note_ = m.on_air ? (restarted ? "joined " : "in step with ") + share_box_ : share_box_ + " is off air";
        if (missing)
            share_note_ += "; " + std::to_string(missing) + " item" + (missing == 1 ? "" : "s") +
                           " not in this library (plain plate)";
        return true;
    }
    const auto it = share_copy_jobs_.find(job);
    if (it == share_copy_jobs_.end())
        return false;
    const auto [box, replace] = it->second;
    share_copy_jobs_.erase(it);
    if (!r.ok) {
        share_copy_note_ = "couldn't copy " + box + "'s rundown: " + r.error;
        alert("warn", share_copy_note_ + ".", "on air");
        return true;
    }
    if (!po_)
        return true;
    int missing = 0;
    std::vector<sched::RunItem> items;
    for (const json::Value& row : r.value["next"].items()) {
        sched::RunItem ri = share_item(row, &missing);
        ri.manual = true;
        items.push_back(std::move(ri));
    }
    const std::size_t n = po_->copy_in(std::move(items), replace);
    share_copy_note_ = "copied " + std::to_string(n) + " item" + (n == 1 ? "" : "s") + " from " + box;
    if (missing)
        share_copy_note_ += " (" + std::to_string(missing) + " not in this library: plain plate)";
    alert("info", "On Air: " + share_copy_note_ + ".", "on air");
    return true;
}

void Desktop::share_click() {
    // The On Air window's MIRROR button: off, then each linked box, then off.
    std::vector<std::string> boxes;
    if (link_book_)
        for (const LinkTarget& t : link_book_->targets())
            boxes.push_back(t.name);
    if (boxes.empty()) {
        alert("info", "Link another PlayPlay box in Settings to mirror its channel.", "on air");
        return;
    }
    std::size_t next = 0;
    if (!share_box_.empty()) {
        const auto at = std::find(boxes.begin(), boxes.end(), share_box_);
        if (at == boxes.end() || at + 1 == boxes.end()) {
            share_stop({});
            return;
        }
        next = std::size_t(at - boxes.begin()) + 1;
    }
    share_box_.clear();
    if (const std::string why = share_start(boxes[next]); !why.empty())
        alert("warn", "Couldn't mirror " + boxes[next] + ": " + why + ".", "on air");
}

json::Value Desktop::share_json() const {
    json::Value o = json::Value::object();
    o["mirroring"] = share_box_;
    o["state"] = share_note_;
    o["last_copy"] = share_copy_note_;
    return o;
}

void Desktop::register_share_actions() {
    act_->add({"playout.mirror",
               "Makes this channel follow a linked box's channel: the same item on air at the same point and the "
               "same list to come, read about once a second. Following the schedule is turned off. If that box "
               "stops answering, this channel carries on with what it has. Leave box empty to stop mirroring; "
               "taking the channel by hand (take, skip, hold, stop, follow, add) stops it too.",
               Risk::OnAir,
               {P("box", "string", "a linked box's name from links.list; empty to stop", true)},
               false},
              [this](const json::Value& a) {
                  const std::string box = a["box"].str();
                  if (box.empty()) {
                      share_stop("asked to stop");
                      return R::done(share_json());
                  }
                  if (!share_box_.empty() && share_box_ != box)
                      share_stop("now mirroring " + box);
                  if (const std::string why = share_start(box); !why.empty())
                      return R::fail(why);
                  return R::done(share_json());
              });
    act_->add({"playout.copy",
               "Copies a linked box's list to come into this rundown once, as items added by hand. Runs in the "
               "background; playout.status shows how it went.",
               Risk::OnAir,
               {P("box", "string", "a linked box's name from links.list", true),
                P("replace", "boolean", "true = the copy replaces the whole list to come; false = added at the end")},
               false},
              [this](const json::Value& a) {
                  if (!po_)
                      return R::fail("the playout channel isn't running on this console");
                  LinkTarget t;
                  if (!link_book_ || !link_jobs_ || !link_book_->find_target(a["box"].str(), t))
                      return R::fail("this box isn't linked to " + a["box"].str() +
                                     " (links.list shows the boxes it can use)");
                  const std::uint64_t job = link_jobs_->call(t.name, "playout.status", json::Value::object(), true);
                  if (!job)
                      return R::fail("too many calls to linked boxes are waiting; try again in a moment");
                  share_copy_jobs_[job] = {t.name, a["replace"].as_bool()};
                  share_copy_note_ = "copying from " + t.name;
                  json::Value o = json::Value::object();
                  o["job"] = std::int64_t(job);
                  o["box"] = t.name;
                  return R::done(std::move(o));
              });
}

} // namespace playplay::console
