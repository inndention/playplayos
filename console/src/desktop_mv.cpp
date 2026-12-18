// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Multiviewer layouts in the console: the layout book, the Multiviewer
// window's chooser and tile editor, layouts routed to outputs
// ("multiview:N"), linked boxes' program stills and the mv.* actions.
#include "playplay/console/desktop.hpp"
#include "playplay/console/links.hpp"
#include "playplay/console/mv_build.hpp"

#include "desktop_parts.hpp"

#include <algorithm>
#include <chrono>

namespace playplay::console {

using R = ActionResult;
using namespace desk;

namespace {

ActionParam P(std::string name, std::string type, std::string help, bool required = false,
              std::vector<std::string> choices = {}) {
    return ActionParam{std::move(name), std::move(type), std::move(help), required, std::move(choices)};
}

std::int64_t wall_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

/// Tiles see the switcher through this.
struct DeskFeed final : MvFeed {
    const Switcher& sw;
    const std::map<std::string, MvStill>& stills;
    std::int64_t now;
    DeskFeed(const Switcher& s, const std::map<std::string, MvStill>& st, std::int64_t n) : sw(s), stills(st), now(n) {}
    static int input_of(const std::string& s) {
        if (s.rfind("input:", 0) != 0)
            return -1;
        try {
            return std::stoi(s.substr(6)) - 1;
        } catch (...) {
            return -1;
        }
    }
    const core::FrameRef* frame(const std::string& s) const noexcept override {
        if (s == "program")
            return &sw.program();
        if (s == "preview")
            return &sw.preview();
        const int i = input_of(s);
        if (i >= 0 && std::size_t(i) < sw.source_count())
            return &sw.source(std::size_t(i));
        return nullptr;
    }
    const MvStill* still(const std::string& box) const noexcept override {
        const auto it = stills.find(box);
        return it == stills.end() ? nullptr : &it->second;
    }
    int tally(const std::string& s) const noexcept override {
        if (s == "program")
            return 2;
        if (s == "preview")
            return 1;
        const int i = input_of(s);
        if (i < 0)
            return 0;
        if (std::uint32_t(i) == sw.program_index())
            return 2;
        if (std::uint32_t(i) == sw.preview_index())
            return 1;
        return 0;
    }
    std::string name(const std::string& s) const override {
        if (s == "program")
            return "Program";
        if (s == "preview")
            return "Preview";
        if (s == "clock" || s == "empty")
            return "";
        if (s.rfind("link:", 0) == 0)
            return s.substr(5);
        const int i = input_of(s);
        if (i >= 0 && std::size_t(i) < sw.source_count())
            return std::to_string(i + 1) + "  " + sw.source_name(std::size_t(i));
        return "Input " + std::to_string(i + 1) + " (none)";
    }
    std::int64_t now_ms() const noexcept override { return now; }
};

} // namespace

void Desktop::mv_setup() {
    mv_book_ = std::make_unique<MvBook>(cfg_.state_dir.empty() ? std::string() : cfg_.state_dir + "/multiviews.json");
    std::string why;
    if (!cfg_.state_dir.empty() && !mv_book_->load(&why))
        alert("warning", "Multiviewer layouts: " + why, "multiview");
    mv_win_ = std::make_unique<MvRenderer>();
    register_mv_actions();
}

std::vector<std::string> Desktop::mv_sources(std::size_t inputs) const {
    std::vector<std::string> s = {"empty", "program", "preview"};
    for (std::size_t i = 1; i <= inputs; ++i)
        s.push_back("input:" + std::to_string(i));
    if (link_book_)
        for (const LinkTarget& t : link_book_->targets())
            s.push_back("link:" + t.name);
    s.push_back("clock");
    return s;
}

std::vector<std::string> Desktop::mv_linked_boxes_in_use() const {
    std::vector<std::string> boxes;
    auto take = [&](const MvLayout& l) {
        for (const MvTile& t : l.tiles)
            if (t.source.rfind("link:", 0) == 0 &&
                std::find(boxes.begin(), boxes.end(), t.source.substr(5)) == boxes.end())
                boxes.push_back(t.source.substr(5));
    };
    if (!mv_shown_.empty())
        if (auto l = mv_book_->find(mv_shown_))
            take(*l);
    for (std::uint32_t slot : mv_routed_slots())
        if (auto l = mv_book_->by_slot(slot))
            take(*l);
    return boxes;
}

std::vector<std::uint32_t> Desktop::mv_routed_slots() const {
    std::vector<std::uint32_t> slots;
    if (!io_)
        return slots;
    for (const OutputInfo& o : io_->outputs()) {
        const int code = output_source_code(o.cfg.source);
        if (o.cfg.on && code <= kSourceMultiview(1) && code >= kSourceMultiview(kMvMaxSlots))
            slots.push_back(std::uint32_t(kSourceMultiview(1) - code + 1));
    }
    return slots;
}

void Desktop::mv_tick(std::int64_t now_ms) {
    if (!link_jobs_ || now_ms < mv_next_ms_)
        return;
    mv_next_ms_ = now_ms + 250;
    for (const std::string& box : mv_linked_boxes_in_use()) {
        if (std::any_of(mv_still_jobs_.begin(), mv_still_jobs_.end(), [&](const auto& j) { return j.second == box; }))
            continue;
        const auto due = mv_still_due_.find(box);
        if (due != mv_still_due_.end() && now_ms < due->second)
            continue;
        LinkTarget t;
        if (!link_book_->find_target(box, t))
            continue;
        if (const std::uint64_t job = link_jobs_->call(box, "console.still", json::Value::object(), true))
            mv_still_jobs_[job] = box;
        mv_still_due_[box] = now_ms + 1000;
    }
}

bool Desktop::mv_still_done(std::uint64_t job, const ActionResult& r) {
    const auto it = mv_still_jobs_.find(job);
    if (it == mv_still_jobs_.end())
        return false;
    const std::string box = it->second;
    mv_still_jobs_.erase(it);
    if (!r.ok) {
        mv_still_due_[box] = wall_ms() + 5000; // a box that isn't answering: ask less often
        return true;
    }
    if (auto s = mv_still_from_json(r.value)) {
        s->at_ms = wall_ms();
        mv_stills_[box] = std::move(*s);
    }
    return true;
}

const core::FrameRef* Desktop::multiview_frame(std::uint32_t slot, const Switcher& sw, std::int64_t frame_index) {
    if (!mv_book_ || slot < 1 || slot > kMvMaxSlots)
        return nullptr;
    const auto l = mv_book_->by_slot(slot);
    if (!l)
        return nullptr;
    auto& r = mv_out_[slot];
    if (!r)
        r = std::make_unique<MvRenderer>();
    const DeskFeed feed(sw, mv_stills_, wall_ms());
    // Above 720p, draw every third frame (about 10 pictures a second at 30) to spare the air thread.
    const core::FrameDesc d = sw.video_desc();
    const int every = std::uint64_t(d.width) * d.height > 1280u * 720u ? 3 : 2;
    return r->render(*l, feed, d, frame_index, every);
}

bool Desktop::mv_draw_window(Frame& v, const Switcher& sw) {
    sw_seen_ = &sw;
    if (mv_shown_.empty())
        return false;
    const auto l = mv_book_->find(mv_shown_);
    if (!l) {
        mv_shown_.clear();
        mv_edit_ = false;
        return false;
    }
    const DeskFeed feed(sw, mv_stills_, wall_ms());
    mv_win_->draw(*l, feed, v);
    return true;
}

std::string Desktop::mv_new_from_preset(std::size_t inputs, std::string* why) {
    const auto presets = mv_presets(std::uint32_t(inputs));
    MvLayout l = presets[mv_preset_pick_ % presets.size()];
    ++mv_preset_pick_;
    std::string name = l.name;
    for (int n = 2; mv_book_->find(name) && n < 100; ++n)
        name = l.name + " " + std::to_string(n);
    l.name = name;
    if (!mv_book_->put(l, why))
        return {};
    return name;
}

void Desktop::mv_click(std::uint32_t what, std::size_t inputs) {
    const auto lays = mv_book_->layouts();
    switch (what) {
    case 0: { // the layout button: Standard, then each saved layout
        std::size_t at = 0;
        for (std::size_t i = 0; i < lays.size(); ++i)
            if (lays[i].name == mv_shown_)
                at = i + 1;
        const std::size_t next = (at + 1) % (lays.size() + 1);
        mv_shown_ = next == 0 ? std::string() : lays[next - 1].name;
        mv_edit_ = false;
        break;
    }
    case 1:
        mv_edit_ = !mv_edit_ && !mv_shown_.empty();
        break;
    case 2: {
        std::string why;
        const std::string name = mv_new_from_preset(inputs, &why);
        if (name.empty()) {
            alert("warning", "Couldn't add a multiviewer layout: " + why, "multiview");
        } else {
            mv_shown_ = name;
            mv_edit_ = true;
        }
        break;
    }
    case 3:
        if (!mv_shown_.empty()) {
            mv_book_->remove(mv_shown_);
            alert("info", "Removed the multiviewer layout " + mv_shown_ + ".", "multiview");
            mv_shown_.clear();
            mv_edit_ = false;
        }
        break;
    default:
        if (what >= 100 && mv_edit_) {
            // Editing: each click on a tile shows the next source in it.
            auto l = mv_book_->find(mv_shown_);
            const std::size_t i = what - 100;
            if (!l || i >= l->tiles.size())
                break;
            const auto srcs = mv_sources(inputs);
            const auto it = std::find(srcs.begin(), srcs.end(), l->tiles[i].source);
            const std::size_t at = it == srcs.end() ? 0 : std::size_t(it - srcs.begin());
            l->tiles[i].source = srcs[(at + 1) % srcs.size()];
            l->tiles[i].label.clear();
            mv_book_->put(*l);
        }
        break;
    }
}

void Desktop::register_mv_actions() {
    act_->add({"mv.list",
               "The multiviewer layouts: each one's name, its output route (multiview:N), grid and tiles, which one "
               "the Multiviewer window shows, the sources a tile can show and the ready-made layouts.",
               Risk::Read,
               {},
               false},
              [this](const json::Value&) {
                  json::Value o = json::Value::object();
                  json::Value arr = json::Value::array();
                  for (const MvLayout& l : mv_book_->layouts()) {
                      json::Value j = mv_to_json(l);
                      j["route"] = "multiview:" + std::to_string(l.slot);
                      arr.push(std::move(j));
                  }
                  o["layouts"] = std::move(arr);
                  o["shown"] = mv_shown_.empty() ? std::string("Standard") : mv_shown_;
                  const std::size_t inputs = sw_seen_ ? sw_seen_->source_count() : 0;
                  json::Value srcs = json::Value::array();
                  for (const std::string& s : mv_sources(inputs))
                      srcs.push(s);
                  o["sources"] = std::move(srcs);
                  json::Value pre = json::Value::array();
                  for (const MvLayout& l : mv_presets(std::uint32_t(inputs)))
                      pre.push(mv_to_json(l));
                  o["presets"] = std::move(pre);
                  return R::done(std::move(o));
              });
    act_->add({"mv.save",
               "Saves a multiviewer layout (adds it, or replaces the one with the same name, keeping its route). "
               "Tiles sit on a grid of up to 8 by 8 cells and may not overlap. A tile's source is program, "
               "preview, input:N, link:<box> (a linked box's program, as a still about once a second), clock or "
               "empty.",
               Risk::Change,
               {P("layout", "object",
                  "{name, cols, rows, labels, tally, tiles:[{source, label, x, y, w, h}]}; leave out to start "
                  "from a ready-made one with preset"),
                P("preset", "string", "a ready-made layout's name from mv.list, used when layout is left out"),
                P("name", "string", "with preset: the new layout's name")},
               false},
              [this](const json::Value& a) {
                  std::optional<MvLayout> l;
                  std::string why;
                  if (const json::Value* lay = a.find("layout"); lay && !lay->is_null()) {
                      l = mv_from_json(*lay, &why);
                  } else if (const std::string pre = a["preset"].str(); !pre.empty()) {
                      const std::size_t inputs = sw_seen_ ? sw_seen_->source_count() : 0;
                      for (const MvLayout& p : mv_presets(std::uint32_t(inputs)))
                          if (p.name == pre)
                              l = p;
                      if (!l)
                          return R::fail("there's no ready-made layout called " + pre + " (mv.list shows them)");
                      if (const std::string n = a["name"].str(); !n.empty())
                          l->name = n;
                  } else {
                      return R::fail("give a layout, or a preset to start from");
                  }
                  if (!l)
                      return R::fail(why);
                  if (!mv_book_->put(*l, &why))
                      return R::fail(why);
                  const auto saved = mv_book_->find(l->name);
                  json::Value o = mv_to_json(*saved);
                  o["route"] = "multiview:" + std::to_string(saved->slot);
                  return R::done(std::move(o));
              });
    act_->add({"mv.tile",
               "Changes one tile of a saved multiviewer layout: what it shows and its label.",
               Risk::Change,
               {P("layout", "string", "the layout's name", true),
                P("tile", "integer", "the tile, counted from 1 as mv.list lists them", true),
                P("source", "string", "program, preview, input:N, link:<box>, clock or empty"),
                P("label", "string", "the label to show; an empty one shows the source's own name")},
               false},
              [this](const json::Value& a) {
                  auto l = mv_book_->find(a["layout"].str());
                  if (!l)
                      return R::fail("there's no multiviewer layout called " + a["layout"].str());
                  const std::int64_t n = a["tile"].as_int(0);
                  if (n < 1 || std::size_t(n) > l->tiles.size())
                      return R::fail("that layout has tiles 1 to " + std::to_string(l->tiles.size()));
                  MvTile& t = l->tiles[std::size_t(n - 1)];
                  if (const json::Value* s = a.find("source"); s && s->is_string())
                      t.source = s->as_string();
                  if (const json::Value* s = a.find("label"); s && s->is_string())
                      t.label = s->as_string();
                  std::string why;
                  if (!mv_book_->put(*l, &why))
                      return R::fail(why);
                  return R::done(mv_to_json(*mv_book_->find(l->name)));
              });
    act_->add({"mv.show",
               "Shows a multiviewer layout in the Multiviewer window (Standard is the built-in one).",
               Risk::Change,
               {P("layout", "string", "a saved layout's name, or Standard", true)},
               false},
              [this](const json::Value& a) {
                  const std::string n = a["layout"].str();
                  if (n.empty() || n == "Standard" || n == "standard") {
                      mv_shown_.clear();
                  } else {
                      const auto l = mv_book_->find(n);
                      if (!l)
                          return R::fail("there's no multiviewer layout called " + n);
                      mv_shown_ = l->name;
                  }
                  mv_edit_ = false;
                  open(App::Multiviewer);
                  return R::done(json::Value(mv_shown_.empty() ? std::string("Standard") : mv_shown_));
              });
    act_->add({"mv.remove",
               "Removes a saved multiviewer layout. An output routed to it goes dark until it is routed again.",
               Risk::Remove,
               {P("layout", "string", "the layout's name", true)},
               false},
              [this](const json::Value& a) {
                  const auto l = mv_book_->find(a["layout"].str());
                  if (!l || !mv_book_->remove(l->name))
                      return R::fail("there's no multiviewer layout called " + a["layout"].str());
                  if (mv_shown_ == l->name) {
                      mv_shown_.clear();
                      mv_edit_ = false;
                  }
                  return R::done();
              });
    act_->add({"console.still",
               "A small still picture of program (or preview, or a switcher input): {width, height, bgr} with the "
               "pixels as base64 BGR. Linked boxes use it for their multiviewer tiles.",
               Risk::Read,
               {P("source", "string", "program (the default), preview or input:N")},
               false},
              [this](const json::Value& a) {
                  if (!sw_seen_)
                      return R::fail("the switcher isn't running yet");
                  const std::string src = a["source"].str("program");
                  const DeskFeed feed(*sw_seen_, mv_stills_, 0);
                  if (src.rfind("link:", 0) == 0 || src == "clock" || src == "empty" || !mv_source_ok(src))
                      return R::fail("source is program, preview or input:N");
                  const core::FrameRef* f = feed.frame(src);
                  if (!f || !*f)
                      return R::fail("there's no picture for " + src + " right now");
                  return R::done(mv_still_json(**f));
              });
}

} // namespace playplay::console
