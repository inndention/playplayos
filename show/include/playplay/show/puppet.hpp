// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Puppet performance and drawing (docs/nhtv.md). Each rig has a face of 46
// controls (brows by side, lids, cheeks, mouth corners, jaw, lips, blush,
// tears, sweat, ...) and a body (lean, shoulders, breathing, head tilt, nod
// and turn, gaze, two arms with five fingers each, hair that follows the
// head). Emotions cued by the script set where the controls head; the voice
// adds emphasis (nods and brow lifts on stressed syllables, gestures on new
// phrases); springs carry every control there with a little overshoot, so
// the motion settles like a body and not a switch.
//
// The springs run frame by frame from the first frame, so a frame's pose
// depends on the frames before it. To keep random access (a render can
// start anywhere, a frame can be checked alone, the same frame always comes
// out the same), the state is saved every 32 frames when the performance is
// built, and a frame is worked out from the save before it.
#pragma once

#include "playplay/gfx/image.hpp"
#include "playplay/show/expression.hpp"
#include "playplay/show/lipsync.hpp"
#include "playplay/show/scene.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace playplay::show {

/// The face's controls. L and R are the rig's own left and right as drawn
/// (L on the screen's left).
enum Ctl : std::uint8_t {
    BrowInL, BrowInR,   ///< inner brow up (below 0: down)
    BrowOutL, BrowOutR, ///< outer brow up
    BrowDownL, BrowDownR, ///< brow pulled down and in (a frown)
    LidUpL, LidUpR,     ///< upper lid drooping (1 = shut)
    LidLoL, LidLoR,     ///< lower lid raised (a squint)
    EyeWide,            ///< eyes opened wide
    Pupil,              ///< pupils bigger (above 0) or pinned (below 0)
    CheekRaise,
    NoseWrinkle,
    SmileL, SmileR,     ///< mouth corners up
    FrownL, FrownR,     ///< mouth corners down
    MouthWide,          ///< lips stretched
    Pucker,
    Press,              ///< lips pressed thin
    JawOpen,            ///< the jaw dropped, besides the voice
    MouthShift,         ///< the mouth pulled to one side (above 0: to R)
    UpperLip,           ///< upper lip raised (a sneer)
    LowerLip,           ///< lower lip down
    Teeth,              ///< teeth shown, clenched
    Blush,
    Sweat,
    Tears,
    Vein,               ///< the cartoon anger mark
    Sparkle,
    ShockLines,
    Shake,              ///< laughing shakes
    Tremble,
    Lean,               ///< leaning in (below 0: back)
    ShoulderUp,
    HeadTilt,
    HeadDown,           ///< chin down (below 0: up)
    HeadTurn,
    GazeDown,           ///< eyes down (below 0: up)
    GazeAway,           ///< eyes away from whoever they'd look at
    Energy,             ///< how big the voice-driven motion is (1 = normal)
    BlinkRate,
    BreathRate,
    kCtls
};

/// A face: every control's value.
struct Face {
    std::array<double, kCtls> c{};
    double operator[](Ctl k) const noexcept { return c[k]; }
    double& operator[](Ctl k) noexcept { return c[k]; }
};

/// An emotion's face at full strength (Neutral for Mood).
Face emotion_face(Emotion e);
/// The resting face: everything 0 but Energy, BlinkRate and BreathRate at 1.
Face neutral_face();

/// A rig's whole pose at a frame.
struct PuppetPose {
    Face face;
    double gaze_x = 0, gaze_y = 0; ///< -1 to 1: where the pupils point
    double blink = 0;              ///< 0 open to 1 shut
    double turn = 0, tilt = 0, nod = 0; ///< head: turn -1 to 1, tilt in radians, nod in units of 10 px down
    double lean = 0, sway = 0;     ///< body: lean in radians, sway in px
    double shoulder = 0;           ///< shoulders raised, in px
    double breath = 0;             ///< -1 to 1 through a breath
    double hair_dx = 0, hair_dy = 0; ///< hair lagging the head, px
    double brow_kick = 0;          ///< brows flicked up by a stressed syllable
    double seconds = 0;
    std::array<double, 4> hands{}; ///< the screen-left hand x, y, then the screen-right, px from the shoulders' middle
    std::array<double, 10> curls{}; ///< each hand's thumb to little finger, 0 straight to 1 curled
    std::array<Gesture, 2> gesture{Gesture::Rest, Gesture::Rest};
    LipFrame lip;                  ///< after the rig's state (listening rests the mouth)
    double mouth_open = 0;         ///< how far the mouth opens, voice and face together
    RigState state = RigState::Talking;
    Emotion emotion = Emotion::Neutral; ///< what the rig feels now (after its state)
    bool talking = false;
};

/// The performances of every rig in a scene.
class Performance {
  public:
    /// `lips` are the rigs' lip tracks in scene order; `meter` the monitor's.
    Performance(const Scene& scene, const std::vector<LipTrack>& lips, const LipTrack& meter);
    ~Performance();
    Performance(const Performance&) = delete;
    Performance& operator=(const Performance&) = delete;
    PuppetPose pose(std::size_t rig, std::uint64_t frame) const;
    /// What the rig feels at a frame from its cues and state, before the springs.
    Emotion emotion_at(std::size_t rig, std::uint64_t frame, double* intensity = nullptr) const;

    struct Sim;
    struct Drive;
    struct Phrase {
        std::uint64_t start = 0, end = 0;
    };
    struct RigData;

  private:
    Drive drive(std::size_t rig, std::uint64_t frame) const;
    void init(std::size_t rig, Sim& s) const;
    void step(std::size_t rig, Sim& s, std::uint64_t frame) const;
    PuppetPose read(std::size_t rig, const Sim& s, std::uint64_t frame) const;
    Gesture gesture_at(std::size_t rig, std::uint64_t frame, Emotion e, bool talking, std::size_t* hand) const;

    const Scene& scene_;
    const std::vector<LipTrack>& lips_;
    const LipTrack& meter_;
    double fps_ = 60;
    std::vector<std::unique_ptr<RigData>> rigs_;
};

/// Draws a rig at its pose.
void draw_puppet(gfx::Image& img, const Scene& scene, const Rig& rig, const PuppetPose& pose);
/// Where the rig's mouth opening is at its pose: x, y, w, h (the middle of
/// the mouth as drawn; the width and the opening's height, unturned).
std::array<double, 4> puppet_mouth_box(const Scene& scene, const Rig& rig, const PuppetPose& pose);

} // namespace playplay::show
