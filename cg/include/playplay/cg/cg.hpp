// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Character generator: graphics made of boxes, text, pictures and clocks,
// each with its own animation in, animation out and a loop while it is on
// air, plus a whole-graphic repeat (in, hold, out, wait, again).
//
// - Graphic and Element are plain data with JSON (.ppcg files), so the CG
//   editor, the assistant and the command line all make the same thing.
// - presets() and generate() make ready graphics: lower thirds, bugs,
//   slates, banners, an over-the-shoulder box, a score bug, a clock.
// - Renderer draws one moment of a graphic into a BGRA frame. Each element
//   is drawn once into its own picture and then moved, faded, wiped or
//   scaled per frame, so animating costs little.
// - Player runs a graphic on its own thread: take in, take out, change a
//   field, and it publishes each changed picture to a GraphicLayer for the
//   program keyer.
#pragma once

#include "playplay/edit/json.hpp"
#include "playplay/gfx/image.hpp"
#include "playplay/gfx/layer.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace playplay::cg {

namespace json = playplay::json;

/// How an element arrives or leaves.
enum class Move : std::uint8_t {
    Cut,        ///< just there (or gone)
    Fade,
    SlideLeft,  ///< in: from the right, moving left; out: leaving to the left
    SlideRight,
    SlideUp,
    SlideDown,
    WipeLeft,   ///< revealed (in) or hidden (out) from right to left
    WipeRight,
    WipeUp,
    WipeDown,
    Scale,      ///< grows from (in) or shrinks to (out) its centre
    Type,       ///< text: letters appear one by one (out: disappear)
};

enum class Ease : std::uint8_t { Linear, In, Out, InOut, Back };

/// What an element does while the graphic is on air.
enum class LoopKind : std::uint8_t {
    None,
    Pulse,   ///< opacity breathes by `amount` (0..1)
    Blink,   ///< on, then off for `amount` of each period
    Bob,     ///< moves up and down by `amount` of its height
    Scroll,  ///< text scrolls left through its box, round and round
    Shine,   ///< a light band sweeps across it
};

struct Anim {
    Move move = Move::Cut;
    int delay_ms = 0;
    int duration_ms = 400;
    Ease ease = Ease::Out;
    int distance = 0; ///< slides: pixels on the design canvas; 0 = its own width or height
};

struct Loop {
    LoopKind kind = LoopKind::None;
    int period_ms = 2000;
    double amount = 0.25;
};

struct Element {
    enum class Kind : std::uint8_t { Box, Text, Image, Clock };
    enum class Align : std::uint8_t { Left, Center, Right };
    Kind kind = Kind::Box;
    std::string name;
    int x = 0, y = 0, w = 0, h = 0; ///< on the design canvas
    gfx::Colour fill{0, 0, 0, 0};   ///< box: its colour; text: a background behind the text
    gfx::Colour colour{255, 255, 255, 255}; ///< text colour
    std::string text;   ///< text: "{field}" is replaced by that field's value
    std::string image;  ///< image: a PNG path
    std::string format = "%H:%M:%S"; ///< clock: strftime format, local time
    int size = 40;      ///< text pixel size on the design canvas
    Align align = Align::Left;
    bool fit = true;    ///< text: shrink to fit the box width
    int pad = 0;        ///< text: space inside the box
    int radius = 0;     ///< box: rounded corners
    Anim in, out;
    Loop loop;
};

/// The whole graphic's repeat: in, hold, out, wait, again.
struct Repeat {
    int count = 0;  ///< 0 = once, -1 = forever, N = N more times
    int gap_ms = 5000;
};

struct Graphic {
    std::string name = "Untitled";
    int width = 1920, height = 1080; ///< the design canvas; drawn scaled to the output
    std::vector<Element> elements;
    std::map<std::string, std::string> fields; ///< defaults for "{field}"
    int hold_ms = 0; ///< 0 = stays until taken out; otherwise goes out by itself
    Repeat repeat;
};

// --- JSON ------------------------------------------------------------------------------

json::Value to_json(const Graphic& g);
std::optional<Graphic> from_json(const json::Value& v, std::string* error = nullptr);
std::optional<Graphic> load(const std::string& path, std::string* error = nullptr);
bool save(const Graphic& g, const std::string& path, std::string* error = nullptr);

/// Names used in JSON and on screen ("slide_left", "ease_out", "pulse", ...).
const char* name_of(Move m) noexcept;
const char* name_of(Ease e) noexcept;
const char* name_of(LoopKind k) noexcept;
const char* name_of(Element::Kind k) noexcept;
std::optional<Move> move_named(std::string_view s) noexcept;
std::optional<Ease> ease_named(std::string_view s) noexcept;
std::optional<LoopKind> loop_named(std::string_view s) noexcept;
/// The next one along (for the editor's buttons).
Move next(Move m) noexcept;
Ease next(Ease e) noexcept;
LoopKind next(LoopKind k) noexcept;

/// "#rrggbb" or "#rrggbbaa".
std::string hex(gfx::Colour c);
std::optional<gfx::Colour> colour_named(std::string_view s) noexcept;

// --- making graphics -------------------------------------------------------------------

/// The ready-made kinds: lower_third, lower_third_simple, bug, slate, breaking,
/// ots, score, clock, headline, locator.
std::vector<std::string> presets();
/// A ready-made graphic of that kind on a width x height canvas. Null for an
/// unknown kind.
std::optional<Graphic> preset(std::string_view kind, int width = 1920, int height = 1080);

/// A brief for the generator: what it says and how it should look.
struct Brief {
    std::string kind = "lower_third"; ///< one of presets()
    std::string title, subtitle;
    gfx::Colour accent{200, 30, 40, 255};
    std::string position;   ///< "bottom", "top", "left", "right" (where it applies)
    std::string style;      ///< "snappy", "smooth" or "calm": how fast it moves
    bool loop = false;      ///< give it a gentle loop while on air
};
/// A finished graphic from a brief: the preset, the words in its fields, the
/// colour, and animations that suit the style.
Graphic generate(const Brief& b, int width = 1920, int height = 1080);

// --- timing ----------------------------------------------------------------------------

enum class Phase : std::uint8_t { Off, In, On, Out };

/// How long the in and out animations take (the latest element to finish).
int in_ms(const Graphic& g) noexcept;
int out_ms(const Graphic& g) noexcept;

/// One element at one moment.
struct Look {
    bool visible = true;
    double opacity = 1;  ///< 0..1
    double dx = 0, dy = 0; ///< design pixels
    double scale = 1;
    double clip_l = 0, clip_t = 0, clip_r = 1, clip_b = 1; ///< kept part, 0..1 of the element
    double chars = -1;   ///< text: how much shows, 0..1 (-1 = all)
    double scroll = -1;  ///< text: scroll position, 0..1 of one trip (-1 = none)
    double shine = -1;   ///< where the light band is, 0..1 (-1 = none)
};
/// `t_ms` is the time since the phase began; `clock_ms` runs while on air
/// (for loops).
Look look_at(const Element& e, Phase p, double t_ms, double clock_ms) noexcept;
double ease(Ease e, double x) noexcept;

// --- drawing ---------------------------------------------------------------------------

/// Field values over the graphic's defaults, "{name}" replaced. Unknown
/// fields stay as they are written.
std::string fill_in(const std::string& text, const std::map<std::string, std::string>& fields,
                    const std::map<std::string, std::string>& defaults);

class Renderer {
  public:
    explicit Renderer(std::string font = {});
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    /// Draws the graphic at that moment into `dst` (BGRA8, cleared by the
    /// caller), scaled from the design canvas to the frame. Pictures of
    /// elements are kept between calls and redrawn only when what they show
    /// changes.
    void draw(const Graphic& g, const std::map<std::string, std::string>& fields, Phase p, double t_ms,
              double clock_ms, core::Frame& dst);
    /// The same into an owned image (the editor's preview).
    void draw(const Graphic& g, const std::map<std::string, std::string>& fields, Phase p, double t_ms,
              double clock_ms, gfx::Image& dst);
    /// Forget the kept pictures (a new graphic, or the fonts changed).
    void reset();
    /// Whether anything at that moment changes from one frame to the next
    /// (an animation, a loop or a clock). A still graphic is drawn once.
    static bool moving(const Graphic& g, Phase p, double t_ms) noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// --- on air ----------------------------------------------------------------------------

/// What the player is doing, for the console and the command layer.
struct PlayerState {
    std::string graphic;  ///< its name; empty when none is loaded
    Phase phase = Phase::Off;
    int repeats_left = 0;
    std::uint64_t frames = 0; ///< pictures published
};

/// Runs one graphic channel on its own thread at the output's frame rate.
class Player {
  public:
    /// `layer` must outlive the player. `fps` paces the animation.
    Player(gfx::GraphicLayer& layer, double fps, std::string font = {});
    ~Player();
    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;

    /// Loads a graphic (taking off the one on air at once).
    void load(Graphic g);
    void set_field(const std::string& name, const std::string& value);
    void take_in();
    void take_out();
    /// In if it is off or going out, out if it is in or on.
    void toggle();
    PlayerState state() const;
    std::optional<Graphic> graphic() const;
    std::map<std::string, std::string> fields() const;

  private:
    void run();
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::thread thread_;
};

} // namespace playplay::cg
