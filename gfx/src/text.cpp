// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/gfx/image.hpp"

#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>

namespace playplay::gfx {
namespace {

// Decode one UTF-8 code point; bad bytes become U+FFFD.
char32_t next_cp(const std::string& s, std::size_t& i) {
    const auto c = static_cast<unsigned char>(s[i++]);
    if (c < 0x80)
        return c;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : -1;
    if (extra < 0)
        return 0xFFFD;
    char32_t cp = c & (0x3F >> extra);
    while (extra-- > 0) {
        if (i >= s.size() || (static_cast<unsigned char>(s[i]) & 0xC0) != 0x80)
            return 0xFFFD;
        cp = (cp << 6) | (static_cast<unsigned char>(s[i++]) & 0x3F);
    }
    return cp;
}

struct Target {
    std::uint8_t* base;
    std::size_t stride;
    std::int32_t w, h;
};

} // namespace

struct TextRenderer::Impl {
    FT_Library lib = nullptr;
    FT_Face face = nullptr;
    ~Impl() {
        if (face)
            FT_Done_Face(face);
        if (lib)
            FT_Done_FreeType(lib);
    }

    std::int32_t run(const Target* t, std::int32_t x, std::int32_t baseline, const std::string& s,
                     Colour c) {
        FT_UInt prev = 0;
        const bool kern = FT_HAS_KERNING(face);
        for (std::size_t i = 0; i < s.size();) {
            const FT_UInt gi = FT_Get_Char_Index(face, next_cp(s, i));
            if (kern && prev && gi) {
                FT_Vector k;
                if (FT_Get_Kerning(face, prev, gi, FT_KERNING_DEFAULT, &k) == 0)
                    x += static_cast<std::int32_t>(k.x >> 6);
            }
            prev = gi;
            if (FT_Load_Glyph(face, gi, t ? FT_LOAD_RENDER : FT_LOAD_DEFAULT) != 0)
                continue;
            const FT_GlyphSlot g = face->glyph;
            if (t) {
                const FT_Bitmap& bm = g->bitmap;
                const std::int32_t gx = x + g->bitmap_left, gy = baseline - g->bitmap_top;
                for (std::int32_t yy = 0; yy < static_cast<std::int32_t>(bm.rows); ++yy) {
                    const std::int32_t dy = gy + yy;
                    if (dy < 0 || dy >= t->h)
                        continue;
                    const unsigned char* src = bm.buffer + yy * bm.pitch;
                    std::uint8_t* d = t->base + std::size_t(dy) * t->stride;
                    for (std::int32_t xx = 0; xx < static_cast<std::int32_t>(bm.width); ++xx) {
                        const std::int32_t dx = gx + xx;
                        if (dx < 0 || dx >= t->w || src[xx] == 0)
                            continue;
                        const unsigned a = (src[xx] * c.a + 127u) / 255u;
                        std::uint8_t* q = d + std::size_t(dx) * 4;
                        const unsigned ia = 255u - a;
                        const unsigned col[3] = {c.b, c.g, c.r};
                        for (int k = 0; k < 3; ++k)
                            q[k] = static_cast<std::uint8_t>((col[k] * a + 127) / 255 + (q[k] * ia + 127) / 255);
                        q[3] = static_cast<std::uint8_t>(a + (q[3] * ia + 127) / 255);
                    }
                }
            }
            x += static_cast<std::int32_t>(g->advance.x >> 6);
        }
        return x;
    }
};

TextRenderer::TextRenderer(const std::string& font_path, std::uint32_t pixel_size)
    : impl_(std::make_unique<Impl>()) {
    if (FT_Init_FreeType(&impl_->lib) != 0) {
        error_ = "FreeType failed to start";
        return;
    }
    if (font_path.empty() || FT_New_Face(impl_->lib, font_path.c_str(), 0, &impl_->face) != 0) {
        error_ = "cannot open font: " + font_path;
        impl_->face = nullptr;
        return;
    }
    FT_Set_Pixel_Sizes(impl_->face, 0, pixel_size);
}

TextRenderer::~TextRenderer() = default;

bool TextRenderer::ok() const noexcept { return impl_->face != nullptr; }

std::uint32_t TextRenderer::measure(const std::string& utf8) {
    if (!ok())
        return 0;
    return static_cast<std::uint32_t>(std::max(0, impl_->run(nullptr, 0, 0, utf8, {})));
}

std::uint32_t TextRenderer::ascender() const noexcept {
    return ok() ? static_cast<std::uint32_t>(impl_->face->size->metrics.ascender >> 6) : 0;
}

std::uint32_t TextRenderer::line_height() const noexcept {
    return ok() ? static_cast<std::uint32_t>(impl_->face->size->metrics.height >> 6) : 0;
}

std::int32_t TextRenderer::draw(Frame& dst, std::int32_t x, std::int32_t baseline,
                                const std::string& utf8, Colour c) {
    if (!ok())
        return x;
    const Target t{reinterpret_cast<std::uint8_t*>(dst.data), dst.stride,
                   static_cast<std::int32_t>(dst.desc.width), static_cast<std::int32_t>(dst.desc.height)};
    return impl_->run(&t, x, baseline, utf8, c);
}

std::int32_t TextRenderer::draw(Image& dst, std::int32_t x, std::int32_t baseline,
                                const std::string& utf8, Colour c) {
    if (!ok())
        return x;
    const Target t{dst.px.data(), std::size_t(dst.width) * 4, static_cast<std::int32_t>(dst.width),
                   static_cast<std::int32_t>(dst.height)};
    return impl_->run(&t, x, baseline, utf8, c);
}

} // namespace playplay::gfx
