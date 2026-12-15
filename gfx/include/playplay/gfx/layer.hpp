// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Graphics that change now and then: a lower third, a logo, a full-screen
// slate. The control thread draws a new picture only when something changes
// and hands it over; the tick just shows the newest one. Tickers move every
// frame, so they get their own node that slides a pre-drawn strip.
#pragma once

#include "playplay/core/frame_pool.hpp"
#include "playplay/core/graph.hpp"
#include "playplay/core/mpmc_queue.hpp"
#include "playplay/gfx/image.hpp"

#include <array>
#include <atomic>
#include <map>
#include <string>
#include <vector>

namespace playplay::gfx {

using core::FramePool;
using core::FrameRef;
using core::Node;
using core::Tick;

/// One graphics layer. Make it with a BGRA8 pool of at least 3 frames.
/// Draw on the control thread between begin() and publish(); add a
/// LayerSource node to the graph to put the newest picture on a keyer.
class GraphicLayer {
  public:
    explicit GraphicLayer(FramePool& bgra_pool) : pool_(bgra_pool) {}
    ~GraphicLayer();

    /// A cleared, fully transparent frame to draw into, or empty if every
    /// frame is still in use (try again next frame).
    FrameRef begin() noexcept;
    /// Hand a finished picture to the tick. Measures its coverage first so
    /// the keyer only touches the part with something in it.
    void publish(FrameRef f) noexcept;

    /// Tick side: the newest published picture (kept until a newer one comes).
    const FrameRef& current() noexcept;

  private:
    FramePool& pool_;
    core::MpmcQueue<core::Frame*> handoff_{8};
    FrameRef current_;
};

class LayerSource final : public Node {
  public:
    LayerSource(std::string name, GraphicLayer& layer) : Node(std::move(name), 0), layer_(layer) {}
    void process(const Tick&, const FrameRef*, std::size_t, FrameRef& out) noexcept override {
        out = layer_.current();
    }

  private:
    GraphicLayer& layer_;
};

/// A crawl. The control thread draws the whole crawl once into a strip
/// (set_text); each tick the node slides the strip across a band of the
/// picture. Position comes from the house clock frame number, so every
/// machine running the same schedule shows the same crawl position.
class Ticker final : public Node {
  public:
    struct Style {
        std::uint32_t band_y = 0, band_h = 60; ///< where on the picture
        std::uint32_t speed = 4;               ///< pixels per frame
        Colour background{0, 0, 80, 230};
        Colour text{255, 255, 255, 255};
        std::string font;      ///< empty = default_font_path()
        std::uint32_t gap = 120; ///< space between the end of the crawl and its next start
    };

    Ticker(std::string name, FramePool& bgra_pool, Style style);
    void process(const Tick& t, const FrameRef*, std::size_t, FrameRef& out) noexcept override;

    /// Control thread: draw a new crawl. Takes effect on the next tick, from
    /// the left edge of the crawl.
    bool set_text(const std::string& utf8);

  private:
    FramePool& pool_;
    Style style_;
    std::array<Image, 3> strips_;
    std::atomic<int> published_{-1}; // strip index the tick should show
    std::atomic<int> in_use_{-1};    // strip index the tick is showing
    std::int64_t start_index_ = -1;
    int showing_ = -1;
};

/// A template: a picture made of boxes, images and text fields. set() a field
/// and call render(); it redraws only when a field changed.
class Template {
  public:
    struct Element {
        enum class Kind { Box, Text, Image } kind = Kind::Box;
        core::Rect rect{};     ///< box area; for text, x/y is the top-left of the line
        Colour colour{};
        std::string field;     ///< text: the field name; empty means use `literal`
        std::string literal;
        std::uint32_t size = 40; ///< text pixel size
        const gfx::Image* image = nullptr;
        bool fit = false;      ///< text: shrink to fit rect.w
    };

    explicit Template(std::string font = {});
    void add(Element e) { elements_.push_back(std::move(e)); dirty_ = true; }
    void set(const std::string& field, const std::string& value);
    const std::string& get(const std::string& field) const;

    /// Draw into `layer` if anything changed. Returns true if it drew.
    bool render(GraphicLayer& layer);
    bool dirty() const noexcept { return dirty_; }

    /// A two-line lower third: a bar with a name and a title under it.
    static Template lower_third(std::uint32_t width, std::uint32_t height, std::string font = {});

  private:
    TextRenderer& font_at(std::uint32_t size);
    std::string font_;
    std::vector<Element> elements_;
    std::map<std::string, std::string> fields_;
    std::map<std::uint32_t, std::unique_ptr<TextRenderer>> fonts_;
    bool dirty_ = true;
};

} // namespace playplay::gfx
