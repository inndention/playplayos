// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/show/lipsync.hpp"

#include "playplay/show/show_audio.hpp"

#include <algorithm>
#include <cmath>

namespace playplay::show {

const char* viseme_name(Viseme v) noexcept {
    switch (v) {
    case Viseme::Rest: return "rest";
    case Viseme::Small: return "small";
    case Viseme::Open: return "open";
    case Viseme::Wide: return "wide";
    case Viseme::Round: return "round";
    }
    return "rest";
}

LipTrack LipTrack::from_clip(const WavClip& clip, int fps_num, int fps_den, std::uint64_t frames) {
    LipTrack t;
    t.f_.resize(frames);
    const std::size_t ch = std::size_t(std::max(1, clip.channels));
    const std::size_t len = clip.frames();
    float open = 0.0f;
    for (std::uint64_t f = 0; f < frames; ++f) {
        const std::uint64_t a = ShowAudio::samples_at_frame(f, fps_num, fps_den);
        const std::uint64_t b = ShowAudio::samples_at_frame(f + 1, fps_num, fps_den);
        double sum = 0;
        std::uint64_t n = 0, crossings = 0;
        float prev = 0.0f;
        for (std::uint64_t s = a; s < b && s < len; ++s, ++n) {
            float v = 0.0f;
            for (std::size_t c = 0; c < ch; ++c)
                v += clip.samples[s * ch + c];
            v /= float(ch);
            sum += double(v) * double(v);
            if (s > a && ((prev < 0.0f) != (v < 0.0f)))
                ++crossings;
            prev = v;
        }
        LipFrame lf;
        const double rms = n ? std::sqrt(sum / double(n)) : 0.0;
        lf.level_db = float(rms > 0 ? std::max(-96.0, 20.0 * std::log10(rms)) : -96.0);
        // -50 dB is closed, -12 dB is wide open. The mouth opens at once and
        // closes over a few frames, as a real one does.
        const float level = std::clamp((lf.level_db + 50.0f) / 38.0f, 0.0f, 1.0f);
        open = level >= open ? level : std::max(level, open * 0.55f);
        if (open < 0.02f)
            open = 0.0f;
        lf.open = open;
        const double zcr = n > 1 ? double(crossings) / double(n - 1) : 0.0;
        if (open < 0.08f)
            lf.shape = Viseme::Rest;
        else if (open < 0.3f)
            lf.shape = Viseme::Small;
        else if (zcr > 0.12)
            lf.shape = Viseme::Wide;
        else if (zcr < 0.025)
            lf.shape = Viseme::Round;
        else
            lf.shape = Viseme::Open;
        t.f_[f] = lf;
    }
    return t;
}

LipFrame LipTrack::at(std::uint64_t frame) const noexcept { return frame < f_.size() ? f_[frame] : LipFrame{}; }

} // namespace playplay::show
