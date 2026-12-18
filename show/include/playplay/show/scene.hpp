// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// A show's scene and its compositor (docs/nhtv.md). The picture is built in
// five layers, back to front: the set, the monitor on the set, the puppet
// rigs, a shader pass over all three, and CG graphics on top. Everything is
// drawn by code from the scene and the frame number alone: no wall clock, no
// random numbers that aren't seeded by the frame, and no generated images.
// The same scene, stems and frame give the same picture every time, in any
// order, so a render can start anywhere and a frame can be checked alone.
#pragma once

#include "playplay/cg/cg.hpp"
#include "playplay/edit/json.hpp"
#include "playplay/gfx/image.hpp"
#include "playplay/show/expression.hpp"
#include "playplay/show/lipsync.hpp"
#include "playplay/show/wav.hpp"

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace playplay::show {

struct SetLayer {
    gfx::Colour top{26, 16, 51, 255}, bottom{5, 3, 10, 255};
    gfx::Colour floor{42, 24, 64, 255};
    double floor_y = 0.72;                          ///< where the floor starts, 0 to 1 of the height
    gfx::Colour desk{60, 30, 70, 255};              ///< the desk in front of the rigs
    double desk_y = 0.80, desk_h = 0.20;            ///< 0 = no desk
    std::vector<std::pair<double, gfx::Colour>> lights; ///< light columns: x (0 to 1), colour
    gfx::Colour curtain{0, 0, 0, 0};                ///< a folded stage curtain on the back wall (clear = none)
    gfx::Colour phone{0, 0, 0, 0};                  ///< a rotary phone on the desk (clear = none)
    double phone_x = 0.5;                           ///< where the phone sits, 0 to 1 across
};

struct MonitorLayer {
    bool on = false;
    double x = 0.62, y = 0.10, w = 0.32, h = 0.32; ///< 0 to 1 of the frame
    std::string kind = "bars";                     ///< bars, meter, image
    std::string image;                             ///< a PNG, for kind image
    std::string meter_stem;                        ///< the stem a meter shows (kind meter)
    gfx::Colour bezel{18, 18, 22, 255};
};

/// How a rig looks besides talking (phase 4). The listening states hold the
/// mouth at rest whatever the stem does: a host cut off by a caller stops
/// mid-word and listens.
enum class RigState : std::uint8_t { Talking, Listening, ListeningAnnoyed, ListeningSurprised };
/// "talking", "listening", "listening_annoyed", "listening_surprised".
const char* rig_state_name(RigState s) noexcept;
std::optional<RigState> rig_state_from_name(std::string_view s);

struct RigCue {
    std::uint64_t frame = 0;
    RigState state = RigState::Talking;
};

/// A rig coming on or going off (phase 4: the crew walk on and off, or ring
/// in on the set's monitor). From `frame` on, until the next cue.
struct PresenceCue {
    std::uint64_t frame = 0;
    bool here = true;
    std::string place = "stage"; ///< stage (at the rig's spot), or monitor (on the set's monitor, as on a call)
};

/// Frames a rig takes to walk on or off the stage, or for the monitor's static to clear.
inline constexpr std::uint64_t kEntranceFrames = 36;

struct Rig {
    std::string name;
    std::string stem; ///< the ISO stem that drives the mouth ("gary" reads gary_iso.wav)
    double x = 0.5, y = 0.62, scale = 1.0;
    gfx::Colour skin{224, 176, 138, 255}, hair{34, 28, 30, 255}, shirt{51, 85, 170, 255},
        accent{240, 200, 60, 255}, eyes{40, 30, 20, 255};
    std::string head = "round"; ///< round, square, or screen (a robot: a monitor head with a pixel face)
    bool look_left = false;     ///< faces left (the rig on the right)
    std::string hair_style = "cap"; ///< cap, swoop, bob, spiky or bald
    bool lashes = false;        ///< lashes at the eyes' outer corners
    gfx::Colour lips{0, 0, 0, 0}; ///< the lips' colour (clear = from the skin)
    Emotion mood = Emotion::Neutral; ///< how they are when nothing's cued
    double mood_level = 0.5;    ///< and how strongly (0 to 1.5)
    double energy = 1.0;        ///< how much they move (0.2 still to 2 lively)
    std::vector<RigCue> states; ///< from each cue's frame on, in frame order
    std::vector<EmotionCue> emotions; ///< in frame order
    std::vector<GestureCue> gestures; ///< in frame order
    bool here = true;           ///< on at the start (the hosts); off for crew who come on later
    std::string place = "stage"; ///< where it is at the start: stage or monitor
    std::vector<PresenceCue> presence; ///< comings and goings, in frame order
    RigState state_at(std::uint64_t frame) const noexcept;
    /// Where the rig is at a frame: on or off, where, and the frames since it
    /// last came or went (UINT64_MAX if it never has). A rig that just went
    /// off is still seen leaving for kEntranceFrames.
    PresenceCue presence_at(std::uint64_t frame, std::uint64_t* since = nullptr) const noexcept;
};

struct ShaderLayer {
    std::string kind = "none"; ///< none, crt (scanlines and vignette), vignette, grain
    double strength = 0.3;
    std::uint32_t seed = 1;
};

struct CgCue {
    cg::Graphic graphic;
    std::map<std::string, std::string> fields;
    std::uint64_t in_frame = 0, out_frame = 0; ///< out 0 = until the end
};

/// A camera: the part of the stage it frames. x and y are the centre of the
/// shot (0 to 1 across the stage); zoom 1 is the whole stage, 2 is half its
/// width. From `frame` on, until the next cue; `ease_frames` above 0 moves
/// there smoothly from the shot before (a push-in) instead of cutting.
struct CameraCue {
    std::uint64_t frame = 0;
    std::string name = "CAM_1_WIDE";
    double x = 0.5, y = 0.5, zoom = 1.0;
    std::uint32_t ease_frames = 0;
};

struct Scene {
    std::string name = "Untitled show";
    int width = 1920, height = 1080;
    int fps_num = 60, fps_den = 1;
    std::uint64_t frames = 1800;
    SetLayer set;
    MonitorLayer monitor;
    std::vector<Rig> rigs;
    std::vector<CameraCue> cameras; ///< in frame order; none = the wide shot throughout
    ShaderLayer shader;
    std::vector<CgCue> cg;
    /// The shot at a frame (eases worked out), as a cue.
    CameraCue camera_at(std::uint64_t frame) const;
};

/// Reads a scene from JSON (docs/nhtv.md has the fields). CG cues name a
/// graphic file (relative to `base_dir`) or hold one inline.
std::optional<Scene> scene_from_json(const json::Value& v, const std::string& base_dir, std::string* error = nullptr);
std::optional<Scene> load_scene(const std::string& path, std::string* error = nullptr);
/// The scene as JSON (CG cues hold their graphics inline); reads back the same.
json::Value scene_to_json(const Scene& s);

/// The show's sample scene: two hosts at a desk with a monitor and a lower
/// third, 30 s at 1080p60.
Scene sample_scene();

class Performance;

/// Draws frames of a scene.
class Compositor {
  public:
    /// `stems` are the voices by stem name (gary, vixen, ...); a rig whose
    /// stem is missing keeps its mouth shut.
    Compositor(Scene scene, const std::map<std::string, std::shared_ptr<const WavClip>>& stems);
    ~Compositor();
    Compositor(const Compositor&) = delete;
    Compositor& operator=(const Compositor&) = delete;

    const Scene& scene() const noexcept { return scene_; }
    /// The frame's picture: `out` is resized to the scene and fully opaque.
    void render(std::uint64_t frame, gfx::Image& out);
    /// The mouth a rig's voice gives it at a frame (before its state: a
    /// listening rig is drawn with its mouth at rest).
    LipFrame lips(std::size_t rig, std::uint64_t frame) const;
    /// Where a rig's mouth is drawn at a frame (for checks): x, y, w, h.
    std::array<double, 4> mouth_box(std::size_t rig, std::uint64_t frame) const;

  private:
    void draw_set(gfx::Image& img) const;
    void draw_monitor(gfx::Image& img, std::uint64_t frame) const;
    void draw_phone(gfx::Image& img) const;
    void draw_rig(gfx::Image& img, std::size_t rig, std::uint64_t frame) const;
    void draw_monitor_rigs(gfx::Image& img, std::uint64_t frame);
    void draw_shader(gfx::Image& img, std::uint64_t frame);
    void draw_cg(gfx::Image& img, std::uint64_t frame);
    void apply_camera(gfx::Image& img, std::uint64_t frame);

    Scene scene_;
    gfx::Image stage_; ///< the whole stage, before a camera frames it
    std::vector<LipTrack> lips_;
    LipTrack meter_;
    gfx::Image set_cache_, monitor_image_, cg_layer_, monitor_buf_;
    std::vector<std::uint16_t> vig_row_, vig_col_;
    std::unique_ptr<cg::Renderer> cg_;
    std::unique_ptr<Performance> perf_;
};

/// FNV-1a over an image's pixels, for checking that renders match.
std::uint64_t image_hash(const gfx::Image& img, std::uint64_t seed = 0xcbf29ce484222325ull) noexcept;

} // namespace playplay::show
