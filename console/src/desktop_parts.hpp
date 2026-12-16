// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The desktop's own parts that more than one of its source files needs: the
// window record, the shared schedule and the text box numbers.
#pragma once

#include "playplay/console/desktop.hpp"
#include "playplay/console/audio.hpp"
#include "playplay/console/io.hpp"
#include "playplay/sched/sched.hpp"

#include <array>
#include <mutex>
#include <optional>
#include "playplay/console/net.hpp"

#include <string>
#include <vector>

namespace playplay::console {

namespace desk {
// Text box numbers.
enum Field : int {
    L3Name, L3Title, CrawlText, BrowserUrl, WebUrl, EditAsk, EditPath,
    SpotName, SpotHeadline, SpotPoints, SpotAction, SpotContact,
    FilesPath, FilesFilter, FilesName,
    AssistAsk, AutoName, AutoWhen, AutoDo,
    SetOpenRouter, SetAnthropic, SetGemini,          // model keys (shown as dots)
    SetMeshName, SetMeshBridge, SetMeshHub, SetMeshToken,
    SetMeshJoin,                                      // a join code (as secret as the token)
    IoAction, IoArgs, IoOutName, IoOutTarget, IoOutRate,
    NetName, NetUrl, NetOnvif, NetUser, NetPass, NetPtzHost, // a network camera
    CgName, CgText, CgFieldName, CgFieldValue, CgTitle, CgSubtitle,
    SetRemotePass,                                    // the remote desktop password
    SetSharePass,                                     // the Windows file sharing password
    OnAirFind,                                        // the On Air library search
    LinkAddress, LinkCode,                            // linking to another box (the code is secret)
    kFieldCount
};
/// Text boxes that hold a secret: drawn as dots, emptied once saved.
inline bool secret_field(int f) {
    return f == SetOpenRouter || f == SetAnthropic || f == SetGemini || f == SetMeshToken || f == SetMeshJoin || f == NetPass ||
           f == SetRemotePass || f == SetSharePass || f == LinkCode;
}
} // namespace desk

struct Desktop::AiRoute {
    std::mutex m;
    std::string route;
    std::string get() {
        std::lock_guard<std::mutex> l(m);
        return route;
    }
    void set(std::string r) {
        std::lock_guard<std::mutex> l(m);
        route = std::move(r);
    }
};

// What the Settings window shows, read from the files now and then (never
// the secrets themselves: only whether each is set, and its last four).
struct Desktop::SetView {
    std::int64_t read_frame = -1000;
    std::string openrouter, anthropic, gemini; // masked, or where they come from
    std::vector<std::string> routes;
    std::string mesh_name, mesh_bridge, mesh_hub, mesh_token; // token masked
    std::string api_token; // masked
    bool remote_password = false; // a remote desktop password is set
    bool share_here = false;      // this box has Windows file sharing (Samba)
    std::string share_state;      // what the system made of it: on, off, on-no-password, ...
    // From the mesh service's state file: boxes saying hello nearby, and
    // how each sync rule went last time.
    struct NearbyBox {
        std::string name, url;
        bool on_mesh = false;
    };
    std::vector<NearbyBox> nearby;
    std::vector<std::string> syncs;
    bool mesh_running = false;
    std::string join_code;               // shown after "Show join code", for a short while
    std::int64_t join_code_until = 0;    // steady-clock ms it goes away
    std::string status = "Keys are kept readable only by the console's user and are never shown again.";
};

struct Desktop::IoView {
    std::int64_t read_frame = -1000;
    std::vector<CameraInfo> cameras;
    Devices devices;
    std::vector<std::string> claims;
    std::vector<Binding> bindings;
    std::vector<OutputInfo> outputs;
    std::vector<std::string> screens; // spare screens for display outputs
    std::vector<std::string> cams;    // free virtual cameras for virtual outputs
    bool virtual_sound = false;       // the loopback sound card is there
    std::vector<SoundDevice> sound;   // the box's sound cards
    AudioStatus audio;                // program and monitor out, the inputs
    bool learning = false;
    std::string learned;
    std::vector<NetSource> found;   // what the network search found
    std::vector<NetCam> netcams;    // the network cameras added
    std::vector<bool> ptz;          // per camera source: its camera has a PTZ head
    bool searching = false;
    bool claimed(const std::string& id) const {
        for (const auto& c : claims)
            if (c == id)
                return true;
        return false;
    }
};

struct Desktop::Win {
    App app;
    std::int32_t x = 0, y = 0, w = 0, h = 0; // w == 0: not placed yet
    bool minimized = false, maximized = false;
    core::Rect restore{};
    std::uint64_t order = 0; // taskbar order: when it was opened
};

// The schedule the grid, hour log and recipes windows share. Planning a
// week takes a few milliseconds, so it is redone only after a change.
struct Desktop::Sched {
    sched::Schedule s;
    std::string path;
    std::string status;
    sched::Date today, monday;
    int dow = 0, hour = 0;                         // the picked hour
    std::optional<std::array<std::string, 24>> clip; // a copied day
    std::string recipe;                            // the picked recipe
    std::vector<sched::Hour> plan;                 // the shown week
    bool dirty = true, unsaved = false;
    std::uint64_t version = 0;                     // counts changes, for the media cache

    void changed() {
        dirty = true;
        unsaved = true;
        ++version;
    }
    void replan() {
        if (!dirty)
            return;
        sched::Rotation rot;
        plan = sched::plan_days(s, rot, monday, 7);
        dirty = false;
    }
    const sched::Hour* at(int d, int h) {
        replan();
        const std::size_t i = std::size_t(d) * 24 + std::size_t(h);
        return i < plan.size() ? &plan[i] : nullptr;
    }
    std::vector<std::string> names() const {
        std::vector<std::string> out;
        for (const auto& [name, r] : s.recipes)
            out.push_back(name);
        return out;
    }
    sched::Recipe* picked() {
        auto it = s.recipes.find(recipe);
        return it == s.recipes.end() ? nullptr : &it->second;
    }
};

} // namespace playplay::console
