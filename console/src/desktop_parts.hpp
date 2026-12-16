// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The desktop's own parts that more than one of its source files needs: the
// window record, the shared schedule and the text box numbers.
#pragma once

#include "playplay/console/desktop.hpp"
#include "playplay/sched/sched.hpp"

#include <array>
#include <optional>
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
};
} // namespace desk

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

    void changed() {
        dirty = true;
        unsaved = true;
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
