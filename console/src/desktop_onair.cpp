// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The On Air window's wiring: the playout channel (playout.hpp) fed by the
// schedule the desktop edits, its buttons and its actions (playout.*).
#include "playplay/console/desktop.hpp"

#include "desktop_parts.hpp"
#include "playplay/console/audio.hpp"
#include "playplay/console/playout.hpp"
#include "playplay/sched/cache.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace playplay::console {

using R = ActionResult;

namespace {

ActionParam P(std::string name, std::string type, std::string help, bool required = false,
              std::vector<std::string> choices = {}) {
    return ActionParam{std::move(name), std::move(type), std::move(help), required, std::move(choices)};
}

std::string lower_ascii(std::string s) {
    for (char& c : s)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// Where the channel's sound goes: PLAYPLAY_PLAYOUT_AUDIO ("alsa:DEVICE",
// "pulse" or "off"), else the program sound card the Sound tab set, else
// the first sound card when the box has one.
std::string playout_audio(const AudioHub* hub) {
    if (const char* e = std::getenv("PLAYPLAY_PLAYOUT_AUDIO"); e && *e)
        return e;
    struct stat sb {};
    if (::stat("/dev/snd/controlC0", &sb) != 0)
        return "off"; // no sound card on this box
    return hub ? hub->playout_target() : "alsa:default";
}

json::Value view_json(const PlayoutView& pv) {
    auto row = [](const PlayoutRow& r) {
        json::Value o = json::Value::object();
        o["id"] = r.id;
        o["title"] = r.title;
        o["category"] = r.category;
        o["length_ms"] = std::int64_t(r.length);
        o["due_ms"] = r.due;
        o["by_hand"] = r.manual;
        o["file_ready"] = r.ready;
        return o;
    };
    json::Value o = json::Value::object();
    o["state"] = std::string(pv.state == sched::RunState::Playing ? "playing"
                             : pv.state == sched::RunState::Held  ? "held"
                                                                  : "stopped");
    o["follow_schedule"] = pv.follow;
    o["player"] = pv.player;
    if (pv.current) {
        json::Value c = row(*pv.current);
        c["position_ms"] = std::int64_t(pv.position);
        c["remaining_ms"] = std::int64_t(pv.remaining);
        o["on_air"] = std::move(c);
    }
    json::Value next = json::Value::array();
    for (const auto& r : pv.next)
        next.push(row(r));
    o["next"] = std::move(next);
    o["queued_ms"] = std::int64_t(pv.queued);
    json::Value recent = json::Value::array();
    for (const auto& a : pv.recent) {
        json::Value l = json::Value::object();
        l["start_ms"] = a.start;
        l["played_ms"] = std::int64_t(a.played);
        l["id"] = a.id;
        l["title"] = a.title;
        l["ended"] = a.how;
        l["by_hand"] = a.manual;
        recent.push(std::move(l));
    }
    o["as_run"] = std::move(recent);
    return o;
}

} // namespace

void Desktop::playout_follow_audio() {
    if (po_)
        po_->set_audio(playout_audio(audio_));
}


void Desktop::attach_playout(CameraSource* source, const core::FrameDesc& video) {
    if (!source || po_)
        return;
    PlayoutConfig pc;
    if (!cfg_.state_dir.empty())
        pc.asrun_dir = cfg_.state_dir + "/asrun";
    pc.audio = playout_audio(audio_);
    pc.resolve = [this](const sched::RunItem& it) -> std::optional<std::string> {
        if (cache_)
            if (auto p = cache_->play_path(it.id))
                return p;
        if (!it.file.empty() && it.file.front() == '/')
            return it.file;
        return std::nullopt;
    };
    po_ = std::make_unique<Playout>(std::move(pc));
    po_->start(source, video);
    po_->set_schedule(sc_->s);
    po_version_ = sc_->version;
    // The demo schedule never airs by itself: following needs a real one.
    po_->set_follow(set_.playout_follow && !cfg_.schedule_path.empty());
    share_setup(); // a mirror set before a restart carries on
}

void Desktop::onair_tick() {
    if (!po_)
        return;
    if (sc_->version != po_version_) {
        po_->set_schedule(sc_->s);
        po_version_ = sc_->version;
    }
}

std::vector<const sched::Asset*> Desktop::onair_library() const {
    std::vector<const sched::Asset*> out;
    const std::string want = lower_ascii(fields_[desk::OnAirFind]);
    for (const auto& a : sc_->s.library.assets()) {
        if (a.length <= 0)
            continue;
        if (!po_cat_.empty() && a.category != po_cat_)
            continue;
        if (!want.empty() && lower_ascii(a.title).find(want) == std::string::npos &&
            lower_ascii(a.id).find(want) == std::string::npos)
            continue;
        out.push_back(&a);
    }
    std::sort(out.begin(), out.end(), [](const sched::Asset* x, const sched::Asset* y) {
        return lower_ascii(x->title.empty() ? x->id : x->title) < lower_ascii(y->title.empty() ? y->id : y->title);
    });
    return out;
}

void Desktop::onair_click(std::uint32_t what) {
    if (!po_)
        return;
    const PlayoutView pv = po_->view();
    const bool picked = po_pick_ >= 0 && std::size_t(po_pick_) < pv.next.size();
    const std::size_t pick = picked ? std::size_t(po_pick_) : 0;
    if (what == 20) {
        share_click();
        return;
    }
    // Taking the channel by hand stops a mirror: the operator wins.
    if (what <= 9 || what == 13)
        share_stop("the channel was taken by hand");
    switch (what) {
    case 1:
        if (!po_->take())
            alert("info", "Nothing is waiting in the rundown to take.", "on air");
        break;
    case 2: po_->skip(); break;
    case 3: po_->skip_next(); break;
    case 4:
        if (pv.state == sched::RunState::Held)
            po_->resume();
        else
            po_->hold();
        break;
    case 5: po_->halt(); break;
    case 6: {
        const bool on = !po_->follow();
        if (on && cfg_.schedule_path.empty()) {
            alert("info", "Following needs a schedule file; this console runs the demo schedule.", "on air");
            break;
        }
        po_->set_follow(on);
        set_.playout_follow = on;
        save_settings();
        break;
    }
    case 7:
        if (picked && pick > 0 && po_->move(pick, pick - 1))
            po_pick_ = int(pick - 1);
        break;
    case 8:
        if (picked && pick + 1 < pv.next.size() && po_->move(pick, pick + 1))
            po_pick_ = int(pick + 1);
        break;
    case 9:
        if (picked && po_->remove(pick))
            po_pick_ = -1;
        break;
    case 10:
        if (po_lib_page_ > 0)
            --po_lib_page_;
        break;
    case 11: ++po_lib_page_; break; // the draw clamps it
    case 13:
        if (picked && pick > 0 && po_->move(pick, 0))
            po_pick_ = 0;
        break;
    default: break;
    }
}

void Desktop::register_playout_actions() {
    Actions& A = *act_;
    A.add({"playout.status",
           "The channel: what is on air, how far in, what comes next and when, whether it follows the schedule, "
           "the latest as-run lines, and whether it mirrors a linked box (sharing).",
           Risk::Read, {}},
          [this](const json::Value&) {
              if (!po_)
                  return R::fail("the playout channel isn't running on this console");
              json::Value o = view_json(po_->view());
              o["sharing"] = share_json();
              return R::done(std::move(o));
          });
    auto simple = [&](const char* name, const char* help, bool (Playout::*fn)(), const char* none) {
        A.add({name, help, Risk::OnAir, {}}, [this, fn, none](const json::Value&) {
            if (!po_)
                return R::fail("the playout channel isn't running on this console");
            share_stop("the channel was taken by hand");
            if (!((*po_).*fn)())
                return R::fail(none);
            return R::done(view_json(po_->view()));
        });
    };
    simple("playout.take", "End what is on air and start the next item in the rundown now.", &Playout::take,
           "nothing is waiting in the rundown");
    simple("playout.skip", "Drop what is on air (logged as skipped) and go to the next item.", &Playout::skip,
           "nothing is on air or waiting");
    simple("playout.skip_next", "Take the next item out of the rundown without touching what is on air.",
           &Playout::skip_next, "nothing is waiting in the rundown");
    simple("playout.hold", "Freeze the item on air on its current frame; the rundown waits.", &Playout::hold,
           "nothing is playing");
    simple("playout.resume", "Carry on after a hold, from where it stopped.", &Playout::resume, "nothing is held");
    A.add({"playout.stop", "Stop the channel and stop following the schedule. Program keeps whatever source it has.",
           Risk::OnAir, {}},
          [this](const json::Value&) {
              if (!po_)
                  return R::fail("the playout channel isn't running on this console");
              share_stop("the channel was stopped");
              po_->halt();
              return R::done(view_json(po_->view()));
          });
    A.add({"playout.follow", "Turn following the schedule on or off.", Risk::OnAir,
           {P("on", "boolean", "true = follow the schedule, false = only what is added by hand", true)}},
          [this](const json::Value& a) {
              if (!po_)
                  return R::fail("the playout channel isn't running on this console");
              const bool on = a["on"].as_bool();
              if (on && cfg_.schedule_path.empty())
                  return R::fail("following needs a schedule file; this console runs the demo schedule");
              share_stop("the channel was taken by hand");
              po_->set_follow(on);
              set_.playout_follow = on;
              save_settings();
              return R::done(view_json(po_->view()));
          });
    A.add({"playout.add", "Put a library item in the rundown by hand: next, or at the end.", Risk::OnAir,
           {P("id", "string", "the item's id in the library", true),
            P("next", "boolean", "true = play it next, false = at the end (default)")}},
          [this](const json::Value& a) {
              if (!po_)
                  return R::fail("the playout channel isn't running on this console");
              const sched::Asset* as = sc_->s.library.find(a["id"].str());
              if (!as)
                  return R::fail("no item with that id in the library");
              share_stop("an item was added by hand");
              if (!po_->add(*as, a.find("next") && a["next"].as_bool()))
                  return R::fail("that item has no length, so it can't go in the rundown");
              return R::done(view_json(po_->view()));
          });
}

} // namespace playplay::console
