// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/console/brand.hpp"

#include <cstdlib>
#include <map>
#include <sys/stat.h>

#ifndef PLAYPLAY_CONSOLE_SHARE_DIR
#define PLAYPLAY_CONSOLE_SHARE_DIR "/usr/share/playplay/console"
#endif

namespace playplay::console {

namespace {

bool has_logo(const std::string& dir) {
    struct stat st{};
    return !dir.empty() && ::stat((dir + "/logo.png").c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

const char* kIconFile[] = {"icon-automation.png", "icon-edit.png", "icon-encode.png", "icon-monitor.png",
                           "icon-audio.png"};
static_assert(sizeof(kIconFile) / sizeof(kIconFile[0]) == std::size_t(BrandIcon::Count));

} // namespace

std::string brand_dir() {
    if (const char* e = std::getenv("PLAYPLAY_BRAND_DIR"); e && *e) {
        const std::string d = e;
        return d != "none" && has_logo(d) ? d : std::string();
    }
    const std::string installed = PLAYPLAY_CONSOLE_SHARE_DIR "/brand";
    if (has_logo(installed))
        return installed;
#ifdef PLAYPLAY_CONSOLE_SOURCE_SHARE_DIR
    const std::string source = PLAYPLAY_CONSOLE_SOURCE_SHARE_DIR "/brand";
    if (has_logo(source))
        return source;
#endif
    return {};
}

struct Brand::Impl {
    std::string dir;
    // Originals, loaded once: an empty image means missing or unreadable.
    std::map<std::string, gfx::Image> original;
    std::map<std::string, bool> tried;
    std::map<std::string, gfx::Image> sized;

    const gfx::Image* load(const std::string& file) {
        if (!tried[file]) {
            tried[file] = true;
            if (!dir.empty())
                original[file] = gfx::load_png(dir + "/" + file);
        }
        auto it = original.find(file);
        return it == original.end() || it->second.width == 0 ? nullptr : &it->second;
    }

    template <typename Make> const gfx::Image* cached(const std::string& key, Make make) {
        auto it = sized.find(key);
        if (it == sized.end())
            it = sized.emplace(key, make()).first;
        return it->second.width ? &it->second : nullptr;
    }
};

Brand& Brand::get() {
    static Brand b;
    return b;
}

Brand::Impl* Brand::impl() {
    if (!impl_) {
        impl_ = new Impl; // lives for the process, like the pictures it hands out
        impl_->dir = brand_dir();
    }
    return impl_;
}

bool Brand::available() { return impl()->load("logo.png") != nullptr; }

const gfx::Image* Brand::wallpaper(std::uint32_t w, std::uint32_t h) {
    const gfx::Image* src = impl()->load("desktop.png");
    if (!src || !w || !h)
        return nullptr;
    return impl()->cached("wall " + std::to_string(w) + "x" + std::to_string(h),
                          [&] { return gfx::cover_image(*src, w, h); });
}

const gfx::Image* Brand::login(std::uint32_t w, std::uint32_t h) {
    const gfx::Image* src = impl()->load("login.png");
    if (!src || !w || !h)
        return nullptr;
    return impl()->cached("login " + std::to_string(w) + "x" + std::to_string(h),
                          [&] { return gfx::cover_image(*src, w, h); });
}

const gfx::Image* Brand::logo(std::uint32_t h) {
    const gfx::Image* src = impl()->load("logo.png");
    if (!src || !h)
        return nullptr;
    const auto w = std::uint32_t((std::uint64_t(src->width) * h + src->height / 2) / src->height);
    return impl()->cached("logo " + std::to_string(h), [&] { return gfx::scale_image(*src, w, h); });
}

const gfx::Image* Brand::icon(BrandIcon which, std::uint32_t size) {
    if (which == BrandIcon::Count || !size)
        return nullptr;
    const std::string file = kIconFile[std::size_t(which)];
    const gfx::Image* src = impl()->load(file);
    if (!src)
        return nullptr;
    return impl()->cached(file + " " + std::to_string(size), [&] { return gfx::scale_image(*src, size, size); });
}

} // namespace playplay::console
