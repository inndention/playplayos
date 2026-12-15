// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/gfx/layer.hpp"

#include "playplay/core/counters.hpp"

#include <algorithm>
#include <cstring>

namespace playplay::gfx {

GraphicLayer::~GraphicLayer() {
    core::Frame* f = nullptr;
    while (handoff_.try_pop(f))
        FrameRef adopt(f); // drop the reference publish() handed over
}

FrameRef GraphicLayer::begin() noexcept {
    FrameRef f = pool_.acquire();
    if (f)
        clear_bgra(*f);
    return f;
}

void GraphicLayer::publish(FrameRef f) noexcept {
    if (!f)
        return;
    f->active = coverage_bgra(*f);
    if (f->active.empty())
        f->active = core::Rect{0, 0, 0, 1}; // "set, but covers nothing"
    core::Frame* raw = f.get();
    // Move our reference into the queue as a raw pointer; the tick adopts it.
    raw->refs.fetch_add(1, std::memory_order_relaxed);
    if (!handoff_.try_push(raw))
        FrameRef adopt(raw); // queue full: give the extra reference back
}

const FrameRef& GraphicLayer::current() noexcept {
    core::Frame* f = nullptr;
    while (handoff_.try_pop(f))
        current_ = FrameRef(f); // adopts the reference; frees the older picture
    return current_;
}

Ticker::Ticker(std::string name, FramePool& bgra_pool, Style style)
    : Node(std::move(name), 0), pool_(bgra_pool), style_(std::move(style)) {
    if (style_.font.empty())
        style_.font = default_font_path();
}

bool Ticker::set_text(const std::string& utf8) {
    const int a = in_use_.load(std::memory_order_acquire);
    const int p = published_.load(std::memory_order_acquire);
    int slot = 0;
    while (slot == a || slot == p)
        ++slot;
    TextRenderer tr(style_.font, style_.band_h * 3 / 5);
    if (!tr.ok())
        return false;
    const std::uint32_t text_w = tr.measure(utf8);
    const std::uint32_t w = std::max<std::uint32_t>(pool_.desc().width, text_w + style_.gap);
    Image strip(w, style_.band_h);
    const Colour bg = style_.background;
    for (std::uint32_t y = 0; y < strip.height; ++y)
        for (std::uint32_t x = 0; x < strip.width; ++x) {
            std::uint8_t* q = strip.row(y) + std::size_t(x) * 4;
            q[0] = static_cast<std::uint8_t>((bg.b * bg.a + 127) / 255);
            q[1] = static_cast<std::uint8_t>((bg.g * bg.a + 127) / 255);
            q[2] = static_cast<std::uint8_t>((bg.r * bg.a + 127) / 255);
            q[3] = bg.a;
        }
    const auto baseline = static_cast<std::int32_t>((style_.band_h + tr.ascender() * 7 / 10) / 2);
    tr.draw(strip, 0, baseline, utf8, style_.text);
    strips_[static_cast<std::size_t>(slot)] = std::move(strip);
    published_.store(slot, std::memory_order_release);
    return true;
}

void Ticker::process(const Tick& t, const FrameRef*, std::size_t, FrameRef& out) noexcept {
    const int p = published_.load(std::memory_order_acquire);
    if (p != showing_) {
        showing_ = p;
        in_use_.store(p, std::memory_order_release);
        start_index_ = t.index;
    }
    if (showing_ < 0) {
        out.reset();
        return;
    }
    const Image& strip = strips_[static_cast<std::size_t>(showing_)];
    FrameRef f = pool_.acquire();
    if (!f) {
        core::counters().frames_dropped.fetch_add(1, std::memory_order_relaxed);
        out.reset();
        return;
    }
    const std::uint32_t w = f->desc.width;
    const std::uint32_t band_h = std::min(style_.band_h, f->desc.height - std::min(style_.band_y, f->desc.height));
    // The crawl enters from the right edge: screen column x shows strip
    // column (x + offset - w) wrapped.
    const std::uint64_t travelled = std::uint64_t(t.index - start_index_) * style_.speed;
    const std::uint64_t sw = strip.width;
    auto* base = reinterpret_cast<std::uint8_t*>(f->data);
    for (std::uint32_t y = 0; y < band_h; ++y) {
        std::uint8_t* d = base + std::size_t(style_.band_y + y) * f->stride;
        const std::uint8_t* s = strip.row(y);
        std::uint64_t pos = (travelled + sw * 4 - w % sw) % sw; // strip column at screen x = 0
        std::uint32_t x = 0;
        if (travelled < w) { // still entering: left part of the band is empty
            const auto blank = static_cast<std::uint32_t>(w - travelled);
            std::memset(d, 0, std::size_t(blank) * 4);
            x = blank;
            pos = 0;
        }
        while (x < w) {
            const auto run = static_cast<std::uint32_t>(std::min<std::uint64_t>(w - x, sw - pos));
            std::memcpy(d + std::size_t(x) * 4, s + pos * 4, std::size_t(run) * 4);
            x += run;
            pos = 0;
        }
    }
    f->active = core::Rect{0, style_.band_y, w, band_h};
    f->index = t.index;
    core::counters().composite_passes.fetch_add(1, std::memory_order_relaxed);
    out = std::move(f);
}

Template::Template(std::string font) : font_(font.empty() ? default_font_path() : std::move(font)) {}

void Template::set(const std::string& field, const std::string& value) {
    auto it = fields_.find(field);
    if (it != fields_.end() && it->second == value)
        return;
    fields_[field] = value;
    dirty_ = true;
}

const std::string& Template::get(const std::string& field) const {
    static const std::string empty;
    auto it = fields_.find(field);
    return it == fields_.end() ? empty : it->second;
}

TextRenderer& Template::font_at(std::uint32_t size) {
    auto& slot = fonts_[size];
    if (!slot)
        slot = std::make_unique<TextRenderer>(font_, size);
    return *slot;
}

bool Template::render(GraphicLayer& layer) {
    if (!dirty_)
        return false;
    FrameRef f = layer.begin();
    if (!f)
        return false; // every buffer busy; stay dirty and try next time
    for (const Element& e : elements_) {
        switch (e.kind) {
        case Element::Kind::Box:
            fill_rect_bgra(*f, e.rect, e.colour);
            break;
        case Element::Kind::Image:
            if (e.image)
                draw_image(*f, *e.image, static_cast<std::int32_t>(e.rect.x),
                           static_cast<std::int32_t>(e.rect.y));
            break;
        case Element::Kind::Text: {
            const std::string& s = e.field.empty() ? e.literal : get(e.field);
            if (s.empty())
                break;
            std::uint32_t size = e.size;
            if (e.fit && e.rect.w)
                while (size > 8 && font_at(size).measure(s) > e.rect.w)
                    size = size * 9 / 10;
            TextRenderer& tr = font_at(size);
            tr.draw(*f, static_cast<std::int32_t>(e.rect.x),
                    static_cast<std::int32_t>(e.rect.y + tr.ascender()), s, e.colour);
            break;
        }
        }
    }
    layer.publish(std::move(f));
    dirty_ = false;
    return true;
}

Template Template::lower_third(std::uint32_t width, std::uint32_t height, std::string font) {
    using K = Element::Kind;
    auto box = [](core::Rect r, Colour c) {
        Element e;
        e.kind = K::Box;
        e.rect = r;
        e.colour = c;
        return e;
    };
    auto text = [](core::Rect r, Colour c, std::string field, std::uint32_t size) {
        Element e;
        e.kind = K::Text;
        e.rect = r;
        e.colour = c;
        e.field = std::move(field);
        e.size = size;
        e.fit = true;
        return e;
    };
    Template t(std::move(font));
    const std::uint32_t x = width / 12, w = width * 5 / 8;
    const std::uint32_t y = height * 3 / 4, h = height / 9;
    t.add(box({x, y, w, h}, {12, 28, 72, 235}));
    t.add(box({x, y, width / 160 + 1, h}, {230, 170, 20, 255}));
    t.add(text({x + w / 30, y + h / 12, w - w / 15, 0}, {255, 255, 255, 255}, "name", h * 9 / 20));
    t.add(text({x + w / 30, y + h * 11 / 20, w - w / 15, 0}, {210, 215, 230, 255}, "title", h * 3 / 10));
    return t;
}

} // namespace playplay::gfx
