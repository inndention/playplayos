// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The studio fabric in the desktop: the master (host/pp_fabric.py) keeps a
// live count of every node's ports, inputs, outputs and encoder and decoder
// engines, and what the studio can run with them. The desktop reads it every
// two seconds: System health shows the count, a machine joining, leaving or
// changing puts a note in the tray saying what it added or took away, and
// studio.status gives the whole picture to the assistant, pp and the API.
#include "playplay/console/desktop.hpp"

#include "desktop_parts.hpp"

#include <cstdlib>
#include <fstream>
#include <sstream>

namespace playplay::console {

namespace {

std::string registry_path(const std::string& configured) {
    if (!configured.empty())
        return configured;
    if (const char* e = std::getenv("PLAYPLAY_STUDIO_REGISTRY"); e && *e)
        return e;
    const char* h = std::getenv("HOME");
    return std::string(h && *h ? h : "/tmp") + "/.local/state/playplay-studio/registry.json";
}

/// "3 encoders (1 nvidia, 2 software)"
std::string kind_line(const json::Value& types, const std::string& kind) {
    std::int64_t total = 0;
    std::string parts;
    for (const auto& [t, n] : types.members()) {
        total += n.as_int();
        parts += (parts.empty() ? "" : ", ") + std::to_string(n.as_int()) + " " + t;
    }
    return std::to_string(total) + " " + kind + (total == 1 ? "" : "s") + (parts.empty() ? "" : " (" + parts + ")");
}

} // namespace

void Desktop::studio_tick(std::int64_t now_ms) {
    if (now_ms < next_studio_ms_)
        return;
    next_studio_ms_ = now_ms + 2'000;
    std::ifstream f(registry_path(cfg_.studio_registry));
    if (!f) {
        studio_line_.clear();
        return;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    auto v = json::parse(ss.str());
    if (!v || !v->is_object())
        return;
    studio_ = std::move(*v);
    const json::Value& nodes = studio_["nodes"];
    std::size_t online = 0;
    for (const auto& n : nodes.items())
        online += n["online"].as_bool() ? 1 : 0;
    studio_line_ = std::to_string(online) + " of " + std::to_string(nodes.size()) + " machines online";
    const json::Value& cap = studio_["capacity"];
    if (cap.is_object()) {
        const json::Value& r = cap["can_run"];
        studio_can_.clear();
        for (const auto& [key, word] : {std::pair<const char*, const char*>{"channels", "channel"},
                                        {"render_workers", "render"}, {"vmx_streams", "stream"}})
            if (const auto n = r[key].as_int())
                studio_can_ += (studio_can_.empty() ? "" : ", ") + std::to_string(n) + " " + word + (n == 1 ? "" : "s");
        if (studio_can_.empty())
            studio_can_ = "nothing yet: join more machines";
    } else {
        studio_can_.clear();
    }
    // New events since we last looked: tell the operator what changed.
    const auto& ev = studio_["events"].items();
    double newest = studio_seen_at_;
    for (const auto& e : ev) {
        const double at = e["at"].as_number();
        if (at <= studio_seen_at_)
            continue;
        newest = std::max(newest, at);
        if (studio_seen_at_ < 0)
            continue; // first read: don't replay history as news
        std::string text;
        for (const auto& w : e["what"].items())
            text += (text.empty() ? "" : "; ") + w.str();
        alert("info", text, "studio");
    }
    studio_seen_at_ = std::max(newest, studio_seen_at_ < 0 ? 0.0 : studio_seen_at_);
}

std::vector<std::pair<std::string, std::string>> Desktop::studio_rows() const {
    std::vector<std::pair<std::string, std::string>> rows;
    if (studio_line_.empty()) {
        rows.push_back({"Studio", "not joined to a studio"});
        return rows;
    }
    rows.push_back({"Studio", studio_line_});
    if (!studio_can_.empty())
        rows.push_back({"  can run", studio_can_});
    const json::Value& c = studio_["count"];
    for (const char* k : {"port", "input", "output", "encoder", "decoder"})
        if (const json::Value* t = c.find(k))
            rows.push_back({std::string("  ") + k + "s", kind_line(*t, k)});
    return rows;
}

void Desktop::register_studio_actions() {
    act_->add({"studio.status",
               "The studio this box belongs to, as its master counts it: every machine and guest (online or not), "
               "the live count of ports, inputs, outputs and encoder and decoder engines by type (NVIDIA, Intel, "
               "AMD, software, professional cards), what the studio can run, and what each join or loss changed.",
               Risk::Read, {}},
              [this](const json::Value&) {
                  if (studio_line_.empty())
                      return ActionResult::fail("this box hasn't seen a studio master's registry");
                  return ActionResult::done(studio_);
              });
}

} // namespace playplay::console
