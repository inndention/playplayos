// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The PlayPlay OS "Titanium" artwork: the logo, the desktop and sign-in
// pictures and the app icons, loaded once and kept at the sizes the desktop
// asks for. Everything here is optional: with no artwork folder the console
// draws its plain look.
#pragma once

#include "playplay/gfx/image.hpp"
#include "playplay/gfx/pixels.hpp"

#include <cstdint>
#include <string>

namespace playplay::console {

enum class BrandIcon { Automation, Edit, Encode, Monitor, Audio, Count };

/// The brand colours: orange accent and the near-black background.
inline constexpr gfx::Colour kBrandAccent{255, 115, 0, 255};
inline constexpr gfx::Colour kBrandBackground{9, 11, 14, 255};

/// The artwork folder: $PLAYPLAY_BRAND_DIR when set ("none" turns the
/// artwork off), else the installed share folder, else the source tree's.
/// Empty when none of them has the logo.
std::string brand_dir();

/// The pictures, decoded on first use and scaled on demand. Each call returns
/// null when that picture is missing. Pointers stay valid for the life of the
/// process. Use from one thread (the console's draw thread).
class Brand {
  public:
    static Brand& get();
    bool available();
    /// desktop.png filling w x h.
    const gfx::Image* wallpaper(std::uint32_t w, std::uint32_t h);
    /// login.png filling w x h.
    const gfx::Image* login(std::uint32_t w, std::uint32_t h);
    /// logo.png at height h, width to match.
    const gfx::Image* logo(std::uint32_t h);
    /// An app icon at size x size.
    const gfx::Image* icon(BrandIcon which, std::uint32_t size);

  private:
    Brand() = default;
    struct Impl;
    Impl* impl();
    Impl* impl_ = nullptr;
};

} // namespace playplay::console
