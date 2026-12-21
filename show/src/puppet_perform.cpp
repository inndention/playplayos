// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The puppets' performance: emotions and gestures, the voice's emphasis and
// the springs that carry a rig from frame to frame (puppet.hpp).
#include "playplay/show/puppet.hpp"

#include <algorithm>
#include <cmath>

namespace playplay::show {

namespace {

constexpr const char* kEmotionNames[] = {
    "mood",      "neutral", "happy",   "joy",     "laughing", "sad",       "crying", "angry",
    "furious",   "annoyed", "surprised", "shocked", "afraid", "panicked",  "disgusted", "smug",
    "confused",  "skeptical", "bored", "tired",   "flirty",   "embarrassed", "proud", "worried",
    "deadpan",   "excited", "thinking", "sarcastic"};
static_assert(sizeof(kEmotionNames) / sizeof(kEmotionNames[0]) == std::size_t(Emotion::Count));

constexpr const char* kGestureNames[] = {"auto",  "rest",        "open_palms", "point",      "shrug",     "fist",
                                         "chest", "chin",        "wave",       "facepalm",   "both_up",   "finger_up",
                                         "arms_crossed", "thumbs_up", "cover_mouth", "stop_hand"};
static_assert(sizeof(kGestureNames) / sizeof(kGestureNames[0]) == std::size_t(Gesture::Count));

double clampd(double v, double lo, double hi) { return std::min(hi, std::max(lo, v)); }

std::uint32_t mix32(std::uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

std::uint32_t hash3(std::uint32_t seed, std::uint64_t a, std::uint32_t b) {
    return mix32(seed ^ mix32(std::uint32_t(a) ^ mix32(std::uint32_t(a >> 32) + b * 0x9e3779b9U)));
}

double unit(std::uint32_t h) { return double(h % 10007) / 10006.0; } // 0 to 1

std::uint32_t name_seed(const std::string& s) {
    std::uint32_t h = 2166136261u;
    for (unsigned char c : s)
        h = (h ^ c) * 16777619u;
    return mix32(h);
}

void put(Face& f, std::initializer_list<std::pair<Ctl, double>> v) {
    for (const auto& [k, x] : v)
        f[k] = x;
}

void both(Face& f, Ctl l, Ctl r, double v) {
    f[l] = v;
    f[r] = v;
}

} // namespace

const char* emotion_name(Emotion e) noexcept {
    const auto i = std::size_t(e);
    return i < std::size_t(Emotion::Count) ? kEmotionNames[i] : "neutral";
}

std::optional<Emotion> emotion_from_name(std::string_view s) {
    for (std::size_t i = 0; i < std::size_t(Emotion::Count); ++i)
        if (s == kEmotionNames[i])
            return Emotion(i);
    return std::nullopt;
}

const char* gesture_name(Gesture g) noexcept {
    const auto i = std::size_t(g);
    return i < std::size_t(Gesture::Count) ? kGestureNames[i] : "auto";
}

std::optional<Gesture> gesture_from_name(std::string_view s) {
    for (std::size_t i = 0; i < std::size_t(Gesture::Count); ++i)
        if (s == kGestureNames[i])
            return Gesture(i);
    return std::nullopt;
}

Face neutral_face() {
    Face f;
    f[Energy] = 1;
    f[BlinkRate] = 1;
    f[BreathRate] = 1;
    return f;
}

Face emotion_face(Emotion e) {
    Face f = neutral_face();
    switch (e) {
    case Emotion::Mood:
    case Emotion::Neutral:
    case Emotion::Count: break;
    case Emotion::Happy:
        both(f, SmileL, SmileR, 0.7);
        both(f, LidLoL, LidLoR, 0.25);
        both(f, BrowInL, BrowInR, 0.2);
        both(f, BrowOutL, BrowOutR, 0.2);
        put(f, {{CheekRaise, 0.4}, {Energy, 1.2}, {HeadTilt, 0.3}, {Lean, 0.15}});
        break;
    case Emotion::Joy:
        both(f, SmileL, SmileR, 1.0);
        both(f, LidLoL, LidLoR, 0.45);
        both(f, BrowInL, BrowInR, 0.35);
        both(f, BrowOutL, BrowOutR, 0.4);
        put(f, {{CheekRaise, 0.8}, {JawOpen, 0.25}, {Teeth, 0.35}, {Sparkle, 0.6}, {Energy, 1.5}, {Lean, 0.25},
                {Blush, 0.2}, {MouthWide, 0.3}, {Pupil, 0.4}});
        break;
    case Emotion::Laughing:
        both(f, SmileL, SmileR, 1.0);
        both(f, LidUpL, LidUpR, 0.7);
        both(f, LidLoL, LidLoR, 0.8);
        both(f, BrowInL, BrowInR, 0.3);
        put(f, {{CheekRaise, 1.0}, {JawOpen, 0.5}, {Teeth, 0.6}, {Shake, 1.0}, {HeadDown, -0.35}, {Energy, 1.4},
                {Tears, 0.25}, {Blush, 0.3}, {MouthWide, 0.4}, {BreathRate, 1.6}});
        break;
    case Emotion::Sad:
        both(f, BrowInL, BrowInR, 0.8);
        both(f, BrowOutL, BrowOutR, -0.4);
        both(f, FrownL, FrownR, 0.6);
        both(f, LidUpL, LidUpR, 0.35);
        put(f, {{HeadDown, 0.45}, {GazeDown, 0.6}, {Energy, 0.6}, {Lean, -0.1}, {ShoulderUp, -0.3}, {BreathRate, 0.8},
                {Press, 0.2}, {BlinkRate, 0.8}});
        break;
    case Emotion::Crying:
        both(f, BrowInL, BrowInR, 1.0);
        both(f, BrowOutL, BrowOutR, -0.5);
        both(f, FrownL, FrownR, 0.9);
        both(f, LidUpL, LidUpR, 0.45);
        both(f, LidLoL, LidLoR, 0.4);
        put(f, {{Tears, 1.0}, {JawOpen, 0.25}, {LowerLip, 0.5}, {HeadDown, 0.5}, {Tremble, 0.5}, {Energy, 0.7},
                {Blush, 0.35}, {BreathRate, 1.5}, {GazeDown, 0.5}});
        break;
    case Emotion::Angry:
        both(f, BrowDownL, BrowDownR, 0.9);
        both(f, BrowInL, BrowInR, -0.3);
        both(f, LidLoL, LidLoR, 0.35);
        both(f, LidUpL, LidUpR, 0.12);
        both(f, FrownL, FrownR, 0.5);
        put(f, {{Press, 0.5}, {NoseWrinkle, 0.4}, {Teeth, 0.3}, {Lean, 0.5}, {Energy, 1.4}, {Vein, 0.5},
                {BreathRate, 1.4}, {Pupil, -0.4}});
        break;
    case Emotion::Furious:
        both(f, BrowDownL, BrowDownR, 1.0);
        both(f, BrowInL, BrowInR, -0.4);
        both(f, LidLoL, LidLoR, 0.5);
        both(f, FrownL, FrownR, 0.7);
        put(f, {{Teeth, 1.0}, {UpperLip, 0.6}, {MouthWide, 0.5}, {JawOpen, 0.12}, {NoseWrinkle, 0.7}, {Lean, 0.8},
                {Energy, 1.8}, {Vein, 1.0}, {Tremble, 0.5}, {BreathRate, 1.8}, {ShoulderUp, 0.3}, {Blush, 0.45},
                {Pupil, -0.6}});
        break;
    case Emotion::Annoyed:
        put(f, {{BrowDownL, 0.6}, {BrowDownR, 0.4}, {FrownL, 0.3}, {FrownR, 0.5}, {Press, 0.6}, {MouthShift, 0.4},
                {HeadTilt, -0.2}, {GazeAway, 0.3}, {Energy, 0.9}});
        both(f, LidUpL, LidUpR, 0.35);
        break;
    case Emotion::Surprised:
        both(f, BrowInL, BrowInR, 0.9);
        both(f, BrowOutL, BrowOutR, 0.9);
        put(f, {{EyeWide, 0.8}, {JawOpen, 0.35}, {Pucker, 0.3}, {Lean, -0.25}, {HeadDown, -0.2}, {Pupil, 0.3},
                {Energy, 1.2}});
        break;
    case Emotion::Shocked:
        both(f, BrowInL, BrowInR, 1.0);
        both(f, BrowOutL, BrowOutR, 1.0);
        put(f, {{EyeWide, 1.0}, {JawOpen, 0.9}, {LowerLip, 0.3}, {Lean, -0.4}, {ShockLines, 1.0}, {Pupil, -0.6},
                {ShoulderUp, 0.5}, {Sweat, 0.4}, {Energy, 1.3}, {BlinkRate, 0.3}});
        break;
    case Emotion::Afraid:
        both(f, BrowInL, BrowInR, 1.0);
        both(f, BrowOutL, BrowOutR, 0.2);
        both(f, FrownL, FrownR, 0.3);
        put(f, {{EyeWide, 0.7}, {MouthWide, 0.5}, {Teeth, 0.4}, {Lean, -0.4}, {ShoulderUp, 0.6}, {Tremble, 0.6},
                {Sweat, 0.7}, {GazeAway, 0.4}, {BreathRate, 1.8}, {Pupil, 0.4}});
        break;
    case Emotion::Panicked:
        both(f, BrowInL, BrowInR, 1.0);
        both(f, BrowOutL, BrowOutR, 0.4);
        put(f, {{EyeWide, 1.0}, {JawOpen, 0.5}, {MouthWide, 0.6}, {Teeth, 0.3}, {Sweat, 1.0}, {Tremble, 1.0},
                {ShoulderUp, 0.7}, {Energy, 1.9}, {BreathRate, 2.4}, {BlinkRate, 1.8}, {GazeAway, 0.6}});
        break;
    case Emotion::Disgusted:
        both(f, BrowDownL, BrowDownR, 0.5);
        both(f, LidLoL, LidLoR, 0.5);
        put(f, {{NoseWrinkle, 1.0}, {UpperLip, 0.9}, {FrownL, 0.6}, {FrownR, 0.3}, {MouthShift, -0.4},
                {Lean, -0.3}, {HeadTilt, 0.25}, {HeadTurn, 0.3}, {GazeAway, 0.2}});
        break;
    case Emotion::Smug:
        put(f, {{SmileL, 0.1}, {SmileR, 0.8}, {MouthShift, 0.5}, {BrowOutL, 0.45}, {BrowDownR, 0.2}, {HeadTilt, 0.25},
                {HeadDown, -0.25}, {Lean, -0.15}, {Energy, 0.9}, {Press, 0.2}});
        both(f, LidUpL, LidUpR, 0.35);
        break;
    case Emotion::Confused:
        put(f, {{BrowInL, 0.8}, {BrowOutL, 0.5}, {BrowDownR, 0.5}, {MouthShift, -0.5}, {Press, 0.3}, {FrownR, 0.3},
                {HeadTilt, 0.55}, {GazeAway, 0.4}, {Energy, 0.8}, {LidLoR, 0.3}});
        break;
    case Emotion::Skeptical:
        put(f, {{BrowOutR, 0.8}, {BrowInR, 0.3}, {BrowDownL, 0.5}, {LidLoL, 0.4}, {MouthShift, 0.5}, {Press, 0.5},
                {HeadTilt, -0.25}, {HeadDown, -0.1}, {Energy, 0.8}});
        both(f, LidUpL, LidUpR, 0.2);
        break;
    case Emotion::Bored:
        both(f, LidUpL, LidUpR, 0.55);
        both(f, BrowInL, BrowInR, -0.1);
        both(f, FrownL, FrownR, 0.2);
        put(f, {{Press, 0.2}, {HeadTilt, 0.35}, {HeadDown, 0.2}, {GazeAway, 0.5}, {Energy, 0.35}, {BlinkRate, 0.6},
                {BreathRate, 0.7}, {Lean, -0.2}});
        break;
    case Emotion::Tired:
        both(f, LidUpL, LidUpR, 0.65);
        both(f, LidLoL, LidLoR, 0.1);
        both(f, BrowInL, BrowInR, 0.3);
        both(f, BrowOutL, BrowOutR, -0.3);
        put(f, {{JawOpen, 0.05}, {HeadDown, 0.35}, {HeadTilt, 0.2}, {Energy, 0.3}, {BlinkRate, 0.5},
                {BreathRate, 0.6}, {ShoulderUp, -0.35}});
        break;
    case Emotion::Flirty:
        put(f, {{SmileL, 0.3}, {SmileR, 0.7}, {BrowOutL, 0.6}, {HeadTilt, 0.4}, {HeadDown, 0.15}, {Blush, 0.5},
                {Sparkle, 0.3}, {Energy, 1.1}, {Pupil, 0.6}, {MouthShift, 0.2}});
        both(f, LidUpL, LidUpR, 0.3);
        break;
    case Emotion::Embarrassed:
        both(f, SmileL, SmileR, 0.3);
        both(f, BrowInL, BrowInR, 0.6);
        put(f, {{Press, 0.3}, {Blush, 1.0}, {GazeDown, 0.6}, {GazeAway, 0.4}, {HeadDown, 0.3}, {ShoulderUp, 0.5},
                {Sweat, 0.5}, {Energy, 0.7}});
        break;
    case Emotion::Proud:
        both(f, SmileL, SmileR, 0.5);
        both(f, LidUpL, LidUpR, 0.25);
        both(f, BrowOutL, BrowOutR, 0.2);
        put(f, {{CheekRaise, 0.3}, {HeadDown, -0.35}, {Lean, -0.2}, {Sparkle, 0.5}, {Energy, 1.1}});
        break;
    case Emotion::Worried:
        both(f, BrowInL, BrowInR, 0.9);
        both(f, BrowOutL, BrowOutR, -0.2);
        both(f, BrowDownL, BrowDownR, 0.2);
        both(f, FrownL, FrownR, 0.4);
        both(f, LidLoL, LidLoR, 0.15);
        put(f, {{Press, 0.4}, {MouthWide, 0.2}, {GazeAway, 0.3}, {Sweat, 0.4}, {Tremble, 0.2}, {BreathRate, 1.3},
                {ShoulderUp, 0.3}});
        break;
    case Emotion::Deadpan:
        both(f, LidUpL, LidUpR, 0.45);
        put(f, {{Press, 0.15}, {Energy, 0.15}, {BlinkRate, 0.4}, {BreathRate, 0.8}});
        break;
    case Emotion::Excited:
        both(f, SmileL, SmileR, 0.9);
        both(f, BrowInL, BrowInR, 0.6);
        both(f, BrowOutL, BrowOutR, 0.6);
        put(f, {{EyeWide, 0.6}, {JawOpen, 0.3}, {Teeth, 0.3}, {CheekRaise, 0.4}, {Sparkle, 1.0}, {Energy, 2.0},
                {Lean, 0.4}, {BreathRate, 1.5}, {Pupil, 0.5}});
        break;
    case Emotion::Thinking:
        put(f, {{BrowInL, 0.5}, {BrowDownR, 0.3}, {Press, 0.4}, {MouthShift, 0.6}, {Pucker, 0.2}, {GazeAway, 0.8},
                {GazeDown, -0.6}, {HeadTilt, 0.3}, {Energy, 0.6}});
        break;
    case Emotion::Sarcastic:
        put(f, {{SmileR, 0.5}, {FrownL, 0.2}, {MouthShift, 0.6}, {BrowOutR, 0.7}, {HeadTilt, -0.3}, {HeadDown, -0.1},
                {Energy, 0.9}, {Press, 0.2}});
        both(f, LidUpL, LidUpR, 0.4);
        break;
    }
    return f;
}

// ---------------------------------------------------------------------------
// The performance

namespace {

// The body's springs, beside the face's.
enum B : std::uint8_t {
    GX, GY, TURN, TILT, NOD, KICK, LEAN, SWAY, SHOULDER, HAIRX, HAIRY, HLX, HLY, HRX, HRY,
    C0, C1, C2, C3, C4, C5, C6, C7, C8, C9, kB
};

struct SpringK {
    double omega, zeta;
};
constexpr SpringK kBodySpring[kB] = {
    {30, 0.85}, {30, 0.85}, {7, 0.75}, {5, 0.6},  {9, 0.45}, {14, 0.5},  {3.5, 0.8}, {2, 0.9},
    {8, 0.55},  {10, 0.3},  {10, 0.3}, {9, 0.55}, {9, 0.55}, {9, 0.55},  {9, 0.55},
    {16, 0.75}, {16, 0.75}, {16, 0.75}, {16, 0.75}, {16, 0.75}, {16, 0.75}, {16, 0.75}, {16, 0.75}, {16, 0.75},
    {16, 0.75}};

void spring(double& x, double& v, double target, double omega, double zeta, double dt) {
    const double a = omega * omega * (target - x) - 2 * zeta * omega * v;
    v += a * dt;
    x += v * dt;
}

// Where each gesture puts a hand, in px from the shoulders' middle for the
// screen-right arm (the left one mirrors it), and its fingers' curl.
struct HandPose {
    double x, y;
    std::array<double, 5> curl;
};
HandPose hand_pose(Gesture g) {
    switch (g) {
    case Gesture::OpenPalms: return {235, 75, {0, 0, 0, 0.05, 0.1}};
    case Gesture::Point: return {300, 68, {0.8, 0, 1, 1, 1}};
    case Gesture::Shrug: return {205, 55, {0.1, 0.1, 0.1, 0.15, 0.2}};
    case Gesture::Fist: return {115, 45, {1, 1, 1, 1, 1}};
    case Gesture::Chest: return {30, 95, {0.2, 0.15, 0.15, 0.2, 0.25}};
    case Gesture::Chin: return {26, -14, {0.6, 0.3, 0.7, 0.8, 0.85}};
    case Gesture::Wave: return {225, -45, {0, 0, 0, 0, 0}};
    case Gesture::Facepalm: return {8, -120, {0.1, 0.05, 0.05, 0.1, 0.15}};
    case Gesture::BothUp: return {225, -115, {0, 0, 0, 0, 0}};
    case Gesture::FingerUp: return {150, 5, {1, 0, 1, 1, 1}};
    case Gesture::ArmsCrossed: return {-58, 128, {0.5, 0.5, 0.5, 0.5, 0.5}};
    case Gesture::ThumbsUp: return {170, 40, {0, 1, 1, 1, 1}};
    case Gesture::CoverMouth: return {6, -62, {0.15, 0.05, 0.05, 0.1, 0.15}};
    case Gesture::StopHand: return {215, 20, {0, 0, 0, 0, 0}};
    case Gesture::Auto:
    case Gesture::Rest:
    case Gesture::Count: break;
    }
    return {70, 215, {0.4, 0.35, 0.4, 0.45, 0.5}};
}

bool both_hands(Gesture g) {
    return g == Gesture::OpenPalms || g == Gesture::Shrug || g == Gesture::BothUp || g == Gesture::ArmsCrossed;
}

// What the hands do while a rig talks, by emotion (picked from by the voice).
std::vector<Gesture> talk_gestures(Emotion e) {
    using G = Gesture;
    switch (e) {
    case Emotion::Happy:
    case Emotion::Joy: return {G::OpenPalms, G::ThumbsUp, G::Point, G::Wave};
    case Emotion::Laughing: return {G::CoverMouth, G::Chest, G::Rest};
    case Emotion::Sad: return {G::Chest, G::Rest};
    case Emotion::Crying: return {G::Facepalm, G::Chest};
    case Emotion::Angry: return {G::Fist, G::Point, G::OpenPalms};
    case Emotion::Furious: return {G::Fist, G::BothUp, G::Point};
    case Emotion::Annoyed: return {G::Facepalm, G::OpenPalms, G::Point, G::StopHand};
    case Emotion::Surprised:
    case Emotion::Shocked: return {G::BothUp, G::CoverMouth, G::OpenPalms};
    case Emotion::Afraid:
    case Emotion::Panicked: return {G::BothUp, G::CoverMouth, G::StopHand};
    case Emotion::Disgusted: return {G::StopHand, G::OpenPalms};
    case Emotion::Smug: return {G::Chest, G::Point, G::FingerUp};
    case Emotion::Confused:
    case Emotion::Thinking: return {G::Chin, G::Shrug, G::FingerUp};
    case Emotion::Skeptical: return {G::Chin, G::FingerUp, G::Shrug};
    case Emotion::Bored:
    case Emotion::Tired: return {G::Chin, G::Rest};
    case Emotion::Flirty: return {G::Wave, G::Chest, G::Chin};
    case Emotion::Embarrassed: return {G::Facepalm, G::Chin};
    case Emotion::Proud: return {G::Chest, G::ThumbsUp, G::Point};
    case Emotion::Worried: return {G::Chest, G::Chin, G::Shrug};
    case Emotion::Deadpan: return {G::Rest};
    case Emotion::Excited: return {G::BothUp, G::Wave, G::Fist, G::OpenPalms};
    case Emotion::Sarcastic: return {G::Shrug, G::OpenPalms, G::FingerUp};
    case Emotion::Mood:
    case Emotion::Neutral:
    case Emotion::Count: break;
    }
    return {G::OpenPalms, G::Point, G::FingerUp, G::Shrug};
}

// What the hands do while a rig listens.
Gesture idle_gesture(Emotion e) {
    switch (e) {
    case Emotion::Annoyed:
    case Emotion::Smug:
    case Emotion::Skeptical: return Gesture::ArmsCrossed;
    case Emotion::Thinking:
    case Emotion::Bored:
    case Emotion::Tired:
    case Emotion::Confused:
    case Emotion::Flirty: return Gesture::Chin;
    case Emotion::Shocked:
    case Emotion::Panicked: return Gesture::CoverMouth;
    case Emotion::Crying:
    case Emotion::Embarrassed: return Gesture::Facepalm;
    case Emotion::Worried:
    case Emotion::Laughing: return Gesture::Chest;
    default: break;
    }
    return Gesture::Rest;
}

} // namespace

struct Performance::Sim {
    std::array<double, kCtls> f{}, fv{};
    std::array<double, kB> b{}, bv{};
    double breath_phase = 0;
};

struct Performance::Drive {
    Face target;
    double face_omega = 13;
    std::array<double, kB> bt{};
    double nod_kick = 0, brow_kick = 0;
    std::array<double, 2> hand_kick{};
    double breath_hz = 0.22;
    double blink = 0;
    RigState state = RigState::Talking;
    Emotion emotion = Emotion::Neutral;
    bool talking = false;
    LipFrame lip;
    std::array<Gesture, 2> gesture{Gesture::Rest, Gesture::Rest};
};

struct Performance::RigData {
    std::uint32_t seed = 1;
    double co_dir = 1;       ///< toward the nearest other rig (-1 left, 1 right)
    std::size_t lead = 1;    ///< the hand that points and waves: the one toward the other rig
    std::vector<Phrase> phrases;
    std::vector<std::uint64_t> onsets;
    std::vector<Sim> saves;  ///< every 32 frames
    mutable Sim cache;
    mutable std::uint64_t cache_frame = ~std::uint64_t(0);
};

namespace {
constexpr std::uint64_t kSaveEvery = 32;

bool has_onset(const std::vector<std::uint64_t>& v, std::uint64_t f) { return std::binary_search(v.begin(), v.end(), f); }
} // namespace

Performance::~Performance() = default;

Performance::Performance(const Scene& scene, const std::vector<LipTrack>& lips, const LipTrack& meter)
    : scene_(scene), lips_(lips), meter_(meter) {
    fps_ = double(scene_.fps_num) / std::max(1, scene_.fps_den);
    if (!(fps_ > 0))
        fps_ = 60;
    const std::size_t n = scene_.rigs.size();
    rigs_.reserve(n);
    for (std::size_t i = 0; i < n; ++i)
        rigs_.push_back(std::make_unique<RigData>());
    for (std::size_t i = 0; i < n; ++i) {
        const Rig& r = scene_.rigs[i];
        RigData& d = *rigs_[i];
        d.seed = name_seed(r.name);
        double best = 1e9;
        d.co_dir = r.look_left ? -1 : 1;
        for (std::size_t j = 0; j < n; ++j) {
            if (j == i)
                continue;
            const double dx = scene_.rigs[j].x - r.x;
            if (std::fabs(dx) < best && dx != 0) {
                best = std::fabs(dx);
                d.co_dir = dx < 0 ? -1 : 1;
            }
        }
        d.lead = d.co_dir < 0 ? 0 : 1;
        // Phrases (stretches of voice, gaps under 0.3 s bridged) and onsets
        // (a syllable that jumps out of the quiet before it).
        const LipTrack& lt = i < lips_.size() ? lips_[i] : meter_;
        const std::uint64_t frames = std::min<std::uint64_t>(lt.size(), scene_.frames + 1);
        const auto bridge = std::uint64_t(std::llround(fps_ * 0.3));
        const auto min_len = std::uint64_t(std::llround(fps_ * 0.15));
        const auto onset_gap = std::uint64_t(std::llround(fps_ * 0.18));
        bool in = false;
        std::uint64_t last_voice = 0, start = 0, last_onset = 0;
        for (std::uint64_t f = 0; f < frames; ++f) {
            const double db = lt.at(f).level_db;
            if (db > -40) {
                if (!in) {
                    if (!d.phrases.empty() && f - d.phrases.back().end <= bridge) {
                        start = d.phrases.back().start;
                        d.phrases.pop_back();
                    } else {
                        start = f;
                    }
                    in = true;
                }
                last_voice = f;
            } else if (in) {
                in = false;
                d.phrases.push_back({start, last_voice});
            }
            double lo = db;
            for (std::uint64_t k = 1; k <= 5 && k <= f; ++k)
                lo = std::min(lo, double(lt.at(f - k).level_db));
            if (db > -32 && db - lo > 8 && (d.onsets.empty() || f - last_onset >= onset_gap)) {
                d.onsets.push_back(f);
                last_onset = f;
            }
        }
        if (in)
            d.phrases.push_back({start, last_voice});
        d.phrases.erase(std::remove_if(d.phrases.begin(), d.phrases.end(),
                                       [&](const Phrase& p) { return p.end - p.start < min_len; }),
                        d.phrases.end());
    }
    // Run every rig from the first frame, saving as it goes.
    for (std::size_t i = 0; i < n; ++i) {
        RigData& d = *rigs_[i];
        Sim s;
        init(i, s);
        d.saves.push_back(s);
        for (std::uint64_t f = 1; f <= scene_.frames; ++f) {
            step(i, s, f);
            if (f % kSaveEvery == 0)
                d.saves.push_back(s);
        }
    }
}

Emotion Performance::emotion_at(std::size_t rig, std::uint64_t frame, double* intensity) const {
    const Rig& r = scene_.rigs[rig];
    Emotion e = Emotion::Mood;
    double in = 1;
    auto it = std::upper_bound(r.emotions.begin(), r.emotions.end(), frame,
                               [](std::uint64_t f, const EmotionCue& c) { return f < c.frame; });
    if (it != r.emotions.begin()) {
        --it;
        e = it->emotion;
        in = it->intensity;
    }
    if (e == Emotion::Mood) {
        e = r.mood;
        in = r.mood_level;
    }
    const RigState st = r.state_at(frame);
    if (st == RigState::ListeningAnnoyed) {
        e = Emotion::Annoyed;
        in = std::max(in, 1.0);
    } else if (st == RigState::ListeningSurprised) {
        e = Emotion::Surprised;
        in = std::max(in, 1.0);
    }
    if (e == Emotion::Mood)
        e = Emotion::Neutral;
    if (intensity)
        *intensity = clampd(in, 0, 1.5);
    return e;
}

Gesture Performance::gesture_at(std::size_t rig, std::uint64_t f, Emotion e, bool talking, std::size_t* hand) const {
    const Rig& r = scene_.rigs[rig];
    const RigData& d = *rigs_[rig];
    *hand = d.lead;
    // A cued gesture holds for its length.
    auto it = std::upper_bound(r.gestures.begin(), r.gestures.end(), f,
                               [](std::uint64_t x, const GestureCue& c) { return x < c.frame; });
    if (it != r.gestures.begin()) {
        --it;
        const auto len = it->frames ? std::uint64_t(it->frames) : std::uint64_t(std::llround(fps_ * 1.5));
        if (f < it->frame + len && it->gesture != Gesture::Auto)
            return it->gesture;
    }
    // While talking: one gesture per phrase, a new one every 2.4 s of it.
    auto p = std::upper_bound(d.phrases.begin(), d.phrases.end(), f,
                              [](std::uint64_t x, const Phrase& ph) { return x < ph.start; });
    if (p != d.phrases.begin()) {
        --p;
        const auto tail = std::uint64_t(std::llround(fps_ * 0.35));
        if (f <= p->end + tail && r.state_at(p->start) == RigState::Talking && (talking || f > p->end)) {
            const auto span = std::max<std::uint64_t>(1, std::uint64_t(std::llround(fps_ * 2.4)));
            const std::uint64_t sub = (f - p->start) / span;
            const std::uint32_t h = hash3(d.seed, p->start, std::uint32_t(sub) + 17);
            const double rest = clampd(0.5 - 0.2 * r.energy, 0.1, 0.6);
            if (unit(h) < rest)
                return Gesture::Rest;
            const auto set = talk_gestures(e);
            return set[(h >> 8) % set.size()];
        }
    }
    // Listening: how the emotion sits, with a shift now and then.
    const auto slot_len = std::max<std::uint64_t>(1, std::uint64_t(std::llround(fps_ * 4.0)));
    const Gesture g = idle_gesture(e);
    if (g != Gesture::Rest && unit(hash3(d.seed, f / slot_len, 29)) < 0.3)
        return Gesture::Rest;
    return g;
}

Performance::Drive Performance::drive(std::size_t rig, std::uint64_t f) const {
    const Rig& r = scene_.rigs[rig];
    const RigData& rd = *rigs_[rig];
    Drive d;
    const double t = double(f) / fps_;
    double inten = 1;
    d.emotion = emotion_at(rig, f, &inten);
    d.state = r.state_at(f);
    const Face nf = neutral_face(), ef = emotion_face(d.emotion);
    for (std::size_t k = 0; k < kCtls; ++k)
        d.target.c[k] = nf.c[k] + (ef.c[k] - nf.c[k]) * inten;
    // How fast the face moves: the cue's ease, else a third of a second.
    double ease = 0.33;
    auto it = std::upper_bound(r.emotions.begin(), r.emotions.end(), f,
                               [](std::uint64_t x, const EmotionCue& c) { return x < c.frame; });
    if (it != r.emotions.begin() && std::prev(it)->ease_frames)
        ease = std::prev(it)->ease_frames / fps_;
    if (d.state == RigState::ListeningAnnoyed || d.state == RigState::ListeningSurprised)
        ease = 0.18;
    d.face_omega = clampd(4.5 / std::max(0.02, ease), 2, 40);

    d.lip = rig < lips_.size() ? lips_[rig].at(f) : LipFrame{};
    if (d.state != RigState::Talking)
        d.lip = LipFrame{};
    d.talking = d.state == RigState::Talking && d.lip.level_db > -50;
    const double energy = clampd(r.energy, 0.05, 3) * std::max(0.05, d.target[Energy]);
    const double talk = d.talking ? clampd((d.lip.level_db + 48) / 30, 0, 1) : 0;
    // The voice on the face: louder lifts the brows and opens the eyes.
    for (Ctl k : {BrowInL, BrowInR})
        d.target[k] += 0.12 * talk * energy;
    for (Ctl k : {BrowOutL, BrowOutR})
        d.target[k] += 0.08 * talk * energy;
    d.target[EyeWide] += 0.06 * talk;

    // Who to look at: the camera or the other host while talking, whoever
    // talks while listening, the monitor when a caller's on.
    int speaker = -1;
    double loudest = -42;
    for (std::size_t j = 0; j < scene_.rigs.size(); ++j) {
        if (j == rig || j >= lips_.size() || scene_.rigs[j].state_at(f) != RigState::Talking)
            continue;
        const double db = lips_[j].at(f).level_db;
        if (db > loudest) {
            loudest = db;
            speaker = int(j);
        }
    }
    const auto slot = std::max<std::uint64_t>(1, std::uint64_t(std::llround(fps_ * 0.9)));
    const std::uint32_t h = hash3(rd.seed, f / slot, 7);
    double gx = 0, gy = 0;
    if (d.talking) {
        gx = unit(h) < 0.55 ? 0 : rd.co_dir * 0.75;
    } else if (speaker >= 0) {
        const double dx = scene_.rigs[std::size_t(speaker)].x - r.x;
        gx = dx < 0 ? -0.8 : 0.8;
        gy = 0.05;
    } else if (scene_.monitor.on && meter_.at(f).level_db > -42) {
        const double mx = scene_.monitor.x + scene_.monitor.w / 2;
        gx = mx < r.x ? -0.6 : 0.6;
        gy = -0.7;
    } else {
        gx = unit(h) < 0.25 ? 0 : rd.co_dir * 0.7;
    }
    const auto sac = std::max<std::uint64_t>(1, std::uint64_t(std::llround(fps_ * 0.4)));
    const std::uint32_t h2 = hash3(rd.seed, f / sac, 11);
    gx += (unit(h2) - 0.5) * 0.18;
    gy += (unit(h2 >> 7) - 0.5) * 0.12;
    const double away = gx != 0 ? (gx < 0 ? 1 : -1) : -rd.co_dir;
    gx += away * d.target[GazeAway] * 0.9;
    gy += d.target[GazeDown] * 0.7;
    d.bt[GX] = clampd(gx, -1, 1);
    d.bt[GY] = clampd(gy, -1, 1);
    d.bt[TURN] = clampd(d.bt[GX] * 0.35 - rd.co_dir * d.target[HeadTurn] * 0.6, -0.8, 0.8);
    const double ph = double(rd.seed % 628) / 100.0;
    d.bt[TILT] = d.target[HeadTilt] * 0.2 * (r.look_left ? -1 : 1) +
                 (std::sin(t * 0.71 + ph) + 0.6 * std::sin(t * 1.37 + ph * 1.7)) * 0.03 * (0.4 + talk * energy);
    d.bt[NOD] = d.target[HeadDown] * 1.2 + 0.08 * std::sin(t * 0.9 + ph * 2.3) * energy;
    d.bt[KICK] = 0;
    d.bt[LEAN] = d.target[Lean] * 0.09 + talk * 0.02 * energy;
    d.bt[SWAY] = std::sin(t * 0.43 + ph * 0.6) * 6 * energy * (0.5 + 0.5 * talk);

    // Emphasis: a nod and a brow flick on stressed syllables; a listener
    // nods along now and then.
    if (d.talking && has_onset(rd.onsets, f)) {
        const std::uint32_t k = hash3(rd.seed, f, 3);
        d.nod_kick = (6 + 8 * unit(k)) * energy;
        if (unit(k >> 9) < 0.5)
            d.brow_kick = (22 + 18 * unit(k >> 3)) * energy;
        d.hand_kick[0] = d.hand_kick[1] = 160 * energy;
    } else if (!d.talking && speaker >= 0 && has_onset(rigs_[std::size_t(speaker)]->onsets, f)) {
        const bool cross = d.emotion == Emotion::Annoyed || d.emotion == Emotion::Angry ||
                           d.emotion == Emotion::Furious || d.emotion == Emotion::Disgusted ||
                           d.emotion == Emotion::Skeptical;
        if (!cross && unit(hash3(rd.seed, f, 5)) < 0.3 * energy)
            d.nod_kick = 5;
    }

    // Hands.
    std::size_t hand = rd.lead;
    const Gesture g = gesture_at(rig, f, d.emotion, d.talking, &hand);
    d.gesture = {Gesture::Rest, Gesture::Rest};
    if (both_hands(g))
        d.gesture = {g, g};
    else
        d.gesture[hand] = g;
    for (std::size_t i = 0; i < 2; ++i) {
        const double side = i == 0 ? -1 : 1;
        HandPose hp = hand_pose(d.gesture[i]);
        double hx = side * hp.x, hy = hp.y;
        if (d.gesture[i] == Gesture::Wave)
            hx += side * 24 * std::sin(t * 2 * 3.14159265358979 * 2.6);
        if (d.gesture[i] == Gesture::Rest)
            hx += side * 6 * std::sin(t * 0.37 + ph + double(i)); // fidget
        d.bt[i == 0 ? HLX : HRX] = hx;
        d.bt[i == 0 ? HLY : HRY] = hy;
        for (std::size_t k = 0; k < 5; ++k)
            d.bt[std::size_t(C0) + i * 5 + k] = hp.curl[k];
        if (d.gesture[i] == Gesture::Rest)
            d.hand_kick[i] = 0;
    }
    d.bt[SHOULDER] = d.target[ShoulderUp] * 14 + (g == Gesture::Shrug ? 12 : 0);
    d.breath_hz = 0.22 * clampd(d.target[BreathRate], 0.2, 4);

    // Blinks: a chance every 1.7 s by the emotion's blink rate; sometimes two.
    const auto span = std::max<std::uint64_t>(4, std::uint64_t(std::llround(fps_ * 1.7)));
    const std::uint64_t bslot = f / span;
    const std::uint32_t bh = hash3(rd.seed, bslot, 13);
    if (unit(bh) < clampd(0.55 * d.target[BlinkRate], 0, 1)) {
        const std::uint64_t at = bslot * span + std::uint64_t(unit(bh >> 5) * double(span) * 0.6);
        const double len = std::max(3.0, fps_ * 0.12 * (1 + 1.2 * std::max(0.0, d.target[LidUpL])));
        for (int rep = 0; rep < (unit(bh >> 11) < 0.2 ? 2 : 1); ++rep) {
            const double s0 = double(at) + rep * len * 1.6;
            if (double(f) >= s0 && double(f) < s0 + len) {
                const double k = (double(f) - s0) / len;
                d.blink = std::max(d.blink, 1.0 - std::fabs(k * 2 - 1));
            }
        }
    }
    return d;
}

namespace {

// Where the hair would sit if it kept up with the head.
double hair_target_x(const std::array<double, kB>& b) { return b[TILT] * 100 + b[SWAY]; }
double hair_target_y(const std::array<double, kB>& b) { return b[NOD] * 6; }

} // namespace

void Performance::init(std::size_t rig, Sim& s) const {
    const Drive d = drive(rig, 0);
    for (std::size_t k = 0; k < kCtls; ++k)
        s.f[k] = d.target.c[k];
    s.b = d.bt;
    s.b[HAIRX] = hair_target_x(s.b);
    s.b[HAIRY] = hair_target_y(s.b);
    s.fv.fill(0);
    s.bv.fill(0);
    s.breath_phase = double(rigs_[rig]->seed % 628) / 100.0;
}

void Performance::step(std::size_t rig, Sim& s, std::uint64_t frame) const {
    const Drive d = drive(rig, frame);
    const double dt = 1.0 / fps_;
    double wmax = d.face_omega;
    for (const SpringK& k : kBodySpring)
        wmax = std::max(wmax, k.omega);
    const int n = std::max(1, int(std::ceil(wmax * dt / 0.35)));
    const double h = dt / n;
    s.bv[NOD] += d.nod_kick;
    s.bv[KICK] += d.brow_kick;
    s.bv[HLY] -= d.hand_kick[0];
    s.bv[HRY] -= d.hand_kick[1];
    for (int i = 0; i < n; ++i) {
        for (std::size_t k = 0; k < kCtls; ++k)
            spring(s.f[k], s.fv[k], d.target.c[k], d.face_omega, 0.62, h);
        for (std::size_t k = 0; k < kB; ++k) {
            double target = d.bt[k];
            if (k == HAIRX)
                target = hair_target_x(s.b);
            else if (k == HAIRY)
                target = hair_target_y(s.b);
            spring(s.b[k], s.bv[k], target, kBodySpring[k].omega, kBodySpring[k].zeta, h);
        }
    }
    s.breath_phase += dt * d.breath_hz * 2 * 3.14159265358979;
    if (s.breath_phase > 1e6)
        s.breath_phase = std::fmod(s.breath_phase, 2 * 3.14159265358979);
}

PuppetPose Performance::read(std::size_t rig, const Sim& s, std::uint64_t frame) const {
    const Drive d = drive(rig, frame);
    PuppetPose p;
    for (std::size_t k = 0; k < kCtls; ++k)
        p.face.c[k] = s.f[k];
    p.gaze_x = clampd(s.b[GX], -1.2, 1.2);
    p.gaze_y = clampd(s.b[GY], -1.2, 1.2);
    p.blink = d.blink;
    p.turn = clampd(s.b[TURN], -1, 1);
    p.tilt = clampd(s.b[TILT], -0.6, 0.6);
    p.nod = clampd(s.b[NOD], -3, 3);
    p.lean = clampd(s.b[LEAN], -0.3, 0.3);
    p.sway = clampd(s.b[SWAY], -30, 30);
    p.shoulder = clampd(s.b[SHOULDER], -10, 25);
    p.breath = std::sin(s.breath_phase);
    p.hair_dx = clampd((s.b[HAIRX] - hair_target_x(s.b)) * 0.9, -14, 14);
    p.hair_dy = clampd((s.b[HAIRY] - hair_target_y(s.b)) * 0.9, -10, 10);
    p.brow_kick = clampd(s.b[KICK], -0.5, 1.6);
    p.seconds = double(frame) / fps_;
    p.hands = {s.b[HLX], s.b[HLY], s.b[HRX], s.b[HRY]};
    for (std::size_t k = 0; k < 10; ++k)
        p.curls[k] = clampd(s.b[std::size_t(C0) + k], 0, 1);
    p.gesture = d.gesture;
    p.lip = d.lip;
    p.state = d.state;
    p.emotion = d.emotion;
    p.talking = d.talking;
    double open = p.lip.open + clampd(p.face[JawOpen], 0, 1.2) * (1 - p.lip.open * 0.6);
    if (!p.talking && p.face[Shake] > 0.2) // laughing between lines: ha, ha
        open += p.face[Shake] * 0.45 * (0.5 + 0.5 * std::sin(p.seconds * 2 * 3.14159265358979 * 4.2));
    p.mouth_open = clampd(open, 0, 1.4);
    return p;
}

PuppetPose Performance::pose(std::size_t rig, std::uint64_t frame) const {
    const RigData& d = *rigs_.at(rig);
    const std::size_t k = std::min<std::size_t>(std::size_t(frame / kSaveEvery), d.saves.size() - 1);
    const std::uint64_t save_frame = std::uint64_t(k) * kSaveEvery;
    Sim s;
    std::uint64_t from;
    if (d.cache_frame != ~std::uint64_t(0) && d.cache_frame <= frame && d.cache_frame >= save_frame) {
        s = d.cache;
        from = d.cache_frame;
    } else {
        s = d.saves[k];
        from = save_frame;
    }
    for (std::uint64_t f = from + 1; f <= frame; ++f)
        step(rig, s, f);
    d.cache = s;
    d.cache_frame = frame;
    return read(rig, s, frame);
}

} // namespace playplay::show
