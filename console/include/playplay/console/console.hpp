// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The operator console: a program/preview switcher on the frame graph, a
// multiviewer drawn to the machine's own screen, keyboard control and a small
// web control page. Phase 0 shows the engine working end to end; the full
// operator interface comes with the phase 2 control surface.
#pragma once

#include "playplay/cg/cg.hpp"
#include "playplay/core/frame_pool.hpp"
#include "playplay/core/graph.hpp"
#include "playplay/gfx/image.hpp"
#include "playplay/gfx/layer.hpp"
#include "playplay/gfx/nodes.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace playplay::link {
class BrowserInput;
}

namespace playplay::console {

class Actions;
class CameraSource;

using core::Frame;
using core::FrameRef;

/// Picks one of its inputs. A missing input shows a "no signal" slate, so a
/// source that stops never takes a hole to air.
class Router final : public core::Node {
  public:
    Router(std::string name, std::size_t inputs, core::FramePool& pool);
    void process(const core::Tick& t, const FrameRef* in, std::size_t n, FrameRef& out) noexcept override;
    void select(std::uint32_t i) noexcept { sel_ = i; }
    std::uint32_t selected() const noexcept { return sel_; }
    /// The selected input sent a picture on the last tick (false: the slate).
    bool live() const noexcept { return live_; }

  private:
    std::uint32_t sel_ = 0;
    bool live_ = true;
    FrameRef slate_;
};

/// Scale a UYVY or BGRA frame into `dst` (BGRA8) at `area`, nearest sample,
/// letterboxed to keep its shape. Opaque output.
void blit_scaled(const Frame& src, Frame& dst, core::Rect area) noexcept;

struct SwitcherConfig {
    std::uint32_t width = 1280, height = 720;
    core::Rate rate = core::rates::ntsc_29_97;
    bool browser = true;
    std::string browser_backend = "wpe";
    std::string browser_url;  ///< empty = the installed clock page
    std::string browser_host; ///< empty = the installed browser host
    /// Camera sources (CAM 1 ...) after the others; the I/O hub feeds them.
    std::uint32_t cameras = 0;
    /// A PLAYOUT source after the cameras, fed by the playout channel.
    bool playout = false;
};

enum class Op : std::uint8_t {
    Preview,      ///< value = source index
    Cut,
    Auto,         ///< dissolve
    Wipe,
    LowerThird,   ///< toggle
    SetLowerThird,///< text = name, text2 = title
    Crawl,        ///< toggle
    SetCrawl,     ///< text
    BrowserUrl,   ///< text = the address the browser input loads
    BrowserReload,
    CastScan,     ///< look for screens on the network now
    CastStart,    ///< text = screen id: send program to it
    CastStop,     ///< text = screen id
    CgLoad,       ///< text = a graphic as JSON (.ppcg); takes the one on air off at once
    CgIn,         ///< take the CG graphic in
    CgOut,        ///< take it out
    CgToggle,
    CgField,      ///< text = field, text2 = value
};

struct Command {
    Op op = Op::Cut;
    std::uint32_t value = 0;
    std::string text, text2;
};

/// A screen on the network that program can be cast to.
struct CastScreen {
    std::string id, name, kind, model, address;
    std::string state; ///< "", "connecting", "playing", "stopped" or "failed: why"
    bool casting = false;
};

/// What the operator sees: copied once a frame for the screen and web page.
struct State {
    std::vector<std::string> sources;
    std::uint32_t program = 0, preview = 1;
    bool in_transition = false;
    bool lower_third = false, crawl = false;
    std::string l3_name, l3_title, crawl_text;
    std::string cg_name;  ///< the graphic loaded on the CG channel
    std::string cg_phase; ///< "off", "in", "on" or "out"
    std::string format;    ///< e.g. "1280x720 29.97"
    std::string browser;   ///< browser input status
    std::string browser_url; ///< the page the browser input shows
    std::string selftest;  ///< "passed", "FAILED" or empty
    std::uint64_t frames = 0, late = 0;
    std::int64_t tick_us = 0; ///< last tick's work time
    bool filler = false;      ///< self-healing has filler on air in program's place
    // Casting (filled by the program, not the switcher).
    std::vector<CastScreen> screens;
    std::string cast;          ///< where the stream is, or why casting is off
    bool cast_scanning = false;
};

class Switcher {
  public:
    explicit Switcher(SwitcherConfig cfg);
    ~Switcher();
    Switcher(const Switcher&) = delete;
    Switcher& operator=(const Switcher&) = delete;

    bool build(std::string* error = nullptr);
    /// Run one frame (engine thread).
    void tick(std::int64_t index) noexcept;
    /// Apply an operator command (engine thread, between ticks).
    void apply(const Command& c);
    /// Restart a stalled browser now and then (engine thread).
    void poll();

    State state() const;
    std::size_t source_count() const noexcept { return sources_.size(); }
    const FrameRef& source(std::size_t i) const noexcept;
    const FrameRef& program() const noexcept;
    const FrameRef& preview() const noexcept;
    /// The source on program sent a picture on the last tick.
    bool program_live() const noexcept;
    /// The source on program: its index and name.
    std::uint32_t program_index() const noexcept;
    /// The input on the preview bus.
    std::uint32_t preview_index() const noexcept { return preview_bus(); }
    const std::string& source_name(std::size_t i) const noexcept;
    const SwitcherConfig& config() const noexcept { return cfg_; }
    /// The program picture format (UYVY).
    const core::FrameDesc& video_desc() const noexcept { return video_; }
    /// The camera sources, for the I/O hub (after build()).
    std::vector<CameraSource*> cameras() const { return cams_; }
    /// The PLAYOUT source (after build()), or null.
    CameraSource* playout() const noexcept { return playout_; }

    std::uint64_t late = 0;
    std::int64_t tick_us = 0;
    std::string selftest;

  private:
    std::uint32_t preview_bus() const noexcept;
    SwitcherConfig cfg_;
    core::FrameDesc video_, bgra_;
    std::vector<std::unique_ptr<core::FramePool>> pools_;
    std::unique_ptr<gfx::GraphicLayer> l3_layer_;
    std::unique_ptr<gfx::Template> l3_;
    std::unique_ptr<gfx::GraphicLayer> cg_layer_;
    std::unique_ptr<cg::Player> cg_;
    std::unique_ptr<link::BrowserInput> browser_;
    std::string browser_status_ = "off";
    std::string browser_url_;
    core::Graph g_;
    std::vector<core::NodeId> sources_;
    std::vector<std::string> names_;
    std::vector<CameraSource*> cams_;
    CameraSource* playout_ = nullptr;
    core::NodeId bus_[2]{}, mix_{}, dsk1_{}, crawl_{}, dsk2_{}, dsk3_{};
    std::string l3_name_ = "PlayPlay OS", l3_title_ = "Operator console", crawl_text_;
    bool l3_on_ = false, crawl_on_ = false;
    std::uint64_t frames_ = 0;
};

/// Draws the multiviewer: preview and program windows with tally, the
/// sources below, status and the key legend.
class Multiviewer {
  public:
    Multiviewer();
    ~Multiviewer();
    void draw(Frame& screen, const Switcher& sw, const State& st);

  private:
    struct Fonts;
    std::unique_ptr<Fonts> f_;
};

/// The keys the console listens for, shared by keyboard and tests.
/// Returns false if the key means nothing.
bool command_for_key(int linux_keycode, Command& out);

/// Command queue and state snapshot shared with the web control thread.
class ControlBus {
  public:
    void push(Command c);
    std::vector<Command> take();
    void publish(const State& s, const Frame* screen_small);
    State state() const;
    /// The last screen picture as a BMP file.
    std::string screen_bmp() const;

  private:
    mutable std::mutex m_;
    std::vector<Command> cmds_;
    State st_;
    std::uint32_t w_ = 0, h_ = 0;
    std::vector<std::uint8_t> px_;
};

/// Minimal HTTP control server on its own thread: the control page, state as
/// JSON, commands and a screen picture. Never touches the engine directly.
class WebControl {
  public:
    explicit WebControl(ControlBus& bus) : bus_(bus) {}
    ~WebControl();
    /// Turns on the API: /api/v1/actions, /api/v1/call, /api/v1/events,
    /// /api/v1/log and /mcp, each needing "Authorization: Bearer <token>".
    /// Call before start(). An empty token leaves the API off.
    void set_actions(Actions* actions, std::string token);
    /// A new token (made in Settings); the old one stops working at once.
    void set_token(std::string token);
    bool start(const std::string& listen, std::string* error = nullptr);
    void stop();
    /// One request (head and body) in, one response out (exposed for tests).
    std::string handle(const std::string& request);

  private:
    void run();
    void serve(int fd);
    std::string api(const std::string& method, const std::string& path, const std::string& query,
                    const std::string& head, const std::string& body);
    ControlBus& bus_;
    Actions* actions_ = nullptr;
    std::string token() const;
    mutable std::mutex token_m_;
    std::string token_;
    int fd_ = -1;
    std::atomic<bool> stop_{false};
    std::thread th_;
    std::mutex conn_m_;
    std::condition_variable conn_cv_;
    int conns_ = 0;
};

std::string url_decode(const std::string& s);
std::string json_escape(const std::string& s);

} // namespace playplay::console
