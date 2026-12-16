// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The CG editor's own state: the graphics library (one .ppcg file each),
// the graphic being edited, the picked element and the animated preview.
#pragma once

#include "playplay/cg/cg.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace playplay::console::detail {

class CgEdit {
  public:
    explicit CgEdit(std::string folder);

    const std::string& folder() const noexcept { return folder_; }
    /// The library's graphics by name (file names without .ppcg), sorted.
    const std::vector<std::string>& names() const noexcept { return names_; }
    void rescan();

    /// Opens a graphic from the library.
    bool open(const std::string& name, std::string* error = nullptr);
    /// Saves the graphic being edited under its own name. A new graphic
    /// whose name is taken by another gets " 2", " 3", ... added.
    bool save(std::string* error = nullptr);
    /// Moves a library graphic into the library's .trash folder.
    bool trash(const std::string& name, std::string* error = nullptr);
    /// Starts editing `g` (a new or generated graphic; not saved yet).
    void start(cg::Graphic g, std::string from = {});
    /// The library file a graphic name is kept in.
    std::string path_for(const std::string& name) const;
    /// A file-safe name: letters, digits, space, - and _ only.
    static std::string clean(const std::string& name);

    cg::Graphic g;          ///< what is being edited
    std::string file;       ///< the library name it was opened or saved as ("" = new)
    bool unsaved = false;
    std::size_t sel = 0;    ///< the picked element
    std::size_t kind = 0;   ///< the ready-made kind New and Generate use
    std::size_t style = 1;  ///< snappy, smooth or calm
    std::size_t accent = 0; ///< the generator's colour
    std::size_t top = 0;    ///< first library row shown
    std::string status = "Pick a graphic, or make one from a ready-made kind or a brief";

    // The preview loops in, hold, out, a pause, again (or holds on).
    cg::Renderer preview;
    std::int64_t preview_start_ms = 0;
    bool preview_loop = true;
    void changed() {
        unsaved = true;
        preview.reset();
    }
    /// Where the preview is at `now_ms`: its phase and the time in it.
    cg::Phase preview_at(std::int64_t now_ms, double& t_ms, double& clock_ms) const;

  private:
    std::string folder_;
    std::vector<std::string> names_;
};

/// The generator's colours, by name.
struct CgAccent {
    const char* name;
    gfx::Colour c;
};
const std::vector<CgAccent>& cg_accents();
extern const char* const kCgStyles[3];

} // namespace playplay::console::detail
