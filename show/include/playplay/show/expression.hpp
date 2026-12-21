// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// What a puppet feels and does with its hands (docs/nhtv.md): emotions a
// script or a reaction cues, and gestures. The puppet's performance
// (puppet.hpp) turns them, with the voice, into a face and a body every frame.
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace playplay::show {

/// The emotions a puppet can show. Mood means "back to the rig's own mood".
enum class Emotion : std::uint8_t {
    Mood,
    Neutral,
    Happy,
    Joy,
    Laughing,
    Sad,
    Crying,
    Angry,
    Furious,
    Annoyed,
    Surprised,
    Shocked,
    Afraid,
    Panicked,
    Disgusted,
    Smug,
    Confused,
    Skeptical,
    Bored,
    Tired,
    Flirty,
    Embarrassed,
    Proud,
    Worried,
    Deadpan,
    Excited,
    Thinking,
    Sarcastic,
    Count
};
const char* emotion_name(Emotion e) noexcept;
std::optional<Emotion> emotion_from_name(std::string_view s);

/// What the hands do. Auto lets the performance pick from the emotion and
/// the voice; the rest hold that gesture for the cue's length.
enum class Gesture : std::uint8_t {
    Auto,
    Rest,
    OpenPalms,
    Point,
    Shrug,
    Fist,
    Chest,
    Chin,
    Wave,
    Facepalm,
    BothUp,
    FingerUp,
    ArmsCrossed,
    ThumbsUp,
    CoverMouth,
    StopHand,
    Count
};
const char* gesture_name(Gesture g) noexcept;
std::optional<Gesture> gesture_from_name(std::string_view s);

/// From `frame` on, until the next cue, a rig shows `emotion` at
/// `intensity` (0 to 1.5), easing in over `ease_frames` (0 = about a third
/// of a second).
struct EmotionCue {
    std::uint64_t frame = 0;
    Emotion emotion = Emotion::Neutral;
    double intensity = 1.0;
    std::uint32_t ease_frames = 0;
};

/// A gesture from `frame` for `frames` frames (0 = a second and a half).
struct GestureCue {
    std::uint64_t frame = 0;
    Gesture gesture = Gesture::Rest;
    std::uint32_t frames = 0;
};

} // namespace playplay::show
