// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#pragma once
//
// Multiviewer builder: layouts of tiles on a grid, each showing a picture
// (program, preview, a switcher input, or a linked box's program), with a
// label, tally and an optional clock tile. Layouts are kept in a small JSON
// file, drawn in the Multiviewer window, and can be routed to an output as
// "multiview:N" like program or preview.
//
// A linked box's tile shows a small still of its program, fetched about once
// a second over the box link (see links.hpp) with its console.still action.
// It is a picture to watch by, not a feed to air.

#include "playplay/core/frame.hpp"
#include "playplay/core/frame_pool.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "playplay/edit/json.hpp"

namespace playplay::console {

namespace json = playplay::json;

struct MvTile {
    /// "program", "preview", "input:N" (from 1), "link:<box>", "clock" or "empty".
    std::string source = "empty";
    std::string label; ///< shown on the tile; empty = the source's own name
    std::uint32_t x = 0, y = 0, w = 1, h = 1; ///< grid cells
    friend bool operator==(const MvTile&, const MvTile&) = default;
};

struct MvLayout {
    std::string name;
    std::uint32_t slot = 0; ///< 1..16, fixed once saved: outputs route "multiview:<slot>"
    std::uint32_t cols = 4, rows = 4;
    std::vector<MvTile> tiles;
    bool labels = true, tally = true;
    friend bool operator==(const MvLayout&, const MvLayout&) = default;
};

inline constexpr std::uint32_t kMvMaxGrid = 8;
inline constexpr std::uint32_t kMvMaxSlots = 16;

/// 1-40 characters: letters, digits, space, . - _ (no space at either end).
bool mv_name_ok(const std::string& name) noexcept;
/// A tile source the builder knows (it need not exist right now).
bool mv_source_ok(const std::string& source) noexcept;
/// Checks a layout: name, grid size, every tile inside the grid, no two
/// tiles overlapping. False with why.
bool mv_check(const MvLayout& l, std::string* why = nullptr);

json::Value mv_to_json(const MvLayout& l);
std::optional<MvLayout> mv_from_json(const json::Value& v, std::string* why = nullptr);

/// Ready-made layouts to start from: "Quad", "3 by 3", "4 by 4",
/// "Program and 5", "Preview program and 8". `inputs` is how many switcher
/// inputs there are; tiles past it are left empty.
std::vector<MvLayout> mv_presets(std::uint32_t inputs);

/// The saved layouts, in a JSON file. Thread-safe.
class MvBook {
  public:
    explicit MvBook(std::string path);
    bool load(std::string* why = nullptr);
    std::vector<MvLayout> layouts() const;
    std::optional<MvLayout> find(const std::string& name) const;
    std::optional<MvLayout> by_slot(std::uint32_t slot) const;
    /// Adds or replaces by name (case-insensitive) and saves. A new layout
    /// takes the lowest free slot; a replaced one keeps its slot.
    bool put(MvLayout l, std::string* why = nullptr);
    bool remove(const std::string& name);

  private:
    bool save_locked(std::string* why);
    std::string path_;
    mutable std::mutex m_;
    std::vector<MvLayout> list_;
};

/// A linked box's program still: small BGR pixels and when they came.
struct MvStill {
    std::uint32_t width = 0, height = 0;
    std::vector<std::uint8_t> bgr; ///< width * height * 3
    std::int64_t at_ms = 0;
};

/// Packs a picture (UYVY or BGRA8) as a still of at most max_w x max_h,
/// shape kept, for the console.still action: {width, height, bgr (base64)}.
json::Value mv_still_json(const core::Frame& f, std::uint32_t max_w = 256, std::uint32_t max_h = 144);
std::optional<MvStill> mv_still_from_json(const json::Value& v);

std::string mv_base64(const std::uint8_t* p, std::size_t n);
std::optional<std::vector<std::uint8_t>> mv_unbase64(const std::string& s);

/// What a renderer needs to fill tiles. Called on the drawing thread.
struct MvFeed {
    virtual ~MvFeed() = default;
    /// The picture for program, preview or input:N; null when there is none.
    virtual const core::FrameRef* frame(const std::string& source) const noexcept = 0;
    /// The latest still from a linked box, or null.
    virtual const MvStill* still(const std::string& box) const noexcept = 0;
    /// 2 = on air (program), 1 = in preview, 0 = neither.
    virtual int tally(const std::string& source) const noexcept = 0;
    /// The name to show for a source (a switcher input's own name).
    virtual std::string name(const std::string& source) const = 0;
    virtual std::int64_t now_ms() const noexcept = 0;
};

/// Draws layouts into a BGRA8 frame. Keeps its fonts between calls.
class MvRenderer {
  public:
    MvRenderer();
    ~MvRenderer();
    void draw(const MvLayout& l, const MvFeed& feed, core::Frame& out);
    /// A layout drawn as a UYVY picture the size of `out` (the program's),
    /// for routed outputs. Drawn afresh every `every` frames and held between;
    /// null if no frame is free yet.
    const core::FrameRef* render(const MvLayout& l, const MvFeed& feed, const core::FrameDesc& out,
                                 std::int64_t frame_index, std::int64_t every = 2);

  private:
    struct Fonts;
    std::unique_ptr<Fonts> f_;
    std::unique_ptr<core::FramePool> canvas_, pool_;
    core::FrameRef last_;
    std::int64_t last_index_ = -1;
    std::string last_name_;
};

} // namespace playplay::console
