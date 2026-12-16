// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Sound for spots: WAV files, the music composer, the voice engines and the
// mix with the bed dipped under the voice.
#include "playplay/spot/spot.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <sstream>

namespace playplay::spot {

// --- WAV ---------------------------------------------------------------------------

namespace {

void put16(std::string& s, std::uint16_t v) {
    s += char(v & 0xFF);
    s += char(v >> 8);
}
void put32(std::string& s, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) s += char((v >> (8 * i)) & 0xFF);
}
std::uint32_t get32(std::string_view b, std::size_t at) {
    std::uint32_t v = 0;
    for (int i = 3; i >= 0; --i) v = (v << 8) | static_cast<unsigned char>(b[at + std::size_t(i)]);
    return v;
}
std::uint16_t get16(std::string_view b, std::size_t at) {
    return std::uint16_t(static_cast<unsigned char>(b[at]) | (static_cast<unsigned char>(b[at + 1]) << 8));
}

std::int16_t clip16(double v) {
    v = std::round(v * 32767.0);
    return std::int16_t(std::clamp(v, -32768.0, 32767.0));
}

} // namespace

std::string wav_bytes(const Audio& a) {
    std::string s;
    const auto data = std::uint32_t(a.samples.size() * 2);
    s += "RIFF";
    put32(s, 36 + data);
    s += "WAVEfmt ";
    put32(s, 16);
    put16(s, 1);
    put16(s, std::uint16_t(a.channels));
    put32(s, std::uint32_t(a.rate));
    put32(s, std::uint32_t(a.rate * a.channels * 2));
    put16(s, std::uint16_t(a.channels * 2));
    put16(s, 16);
    s += "data";
    put32(s, data);
    for (auto v : a.samples) put16(s, std::uint16_t(v));
    return s;
}

bool save_wav(const std::string& path, const Audio& a, std::string* error) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    std::string b = wav_bytes(a);
    if (!f || !f.write(b.data(), std::streamsize(b.size()))) {
        if (error) *error = "can't write " + path;
        return false;
    }
    return true;
}

std::optional<Audio> parse_wav(std::string_view b, std::string* error) {
    auto fail = [&](const char* why) -> std::optional<Audio> {
        if (error) *error = why;
        return std::nullopt;
    };
    if (b.size() < 12 || b.substr(0, 4) != "RIFF" || b.substr(8, 4) != "WAVE") return fail("not a WAV file");
    Audio a;
    bool have_fmt = false;
    std::size_t at = 12;
    while (at + 8 <= b.size()) {
        std::string_view id = b.substr(at, 4);
        std::uint32_t len = get32(b, at + 4);
        std::size_t body = at + 8;
        // a streamed WAV (espeak's --stdout) says 0xFFFFFFFF: take the rest
        std::size_t avail = b.size() - body;
        std::size_t take = len > avail ? avail : len;
        if (id == "fmt ") {
            if (take < 16) return fail("short format chunk");
            std::uint16_t fmt = get16(b, body);
            a.channels = get16(b, body + 2);
            a.rate = int(get32(b, body + 4));
            std::uint16_t bits = get16(b, body + 14);
            if ((fmt != 1 && fmt != 0xFFFE) || bits != 16) return fail("only 16-bit PCM WAV is read");
            if (a.channels < 1 || a.channels > 2 || a.rate < 8000 || a.rate > 192000) return fail("unusual WAV format");
            have_fmt = true;
        } else if (id == "data") {
            if (!have_fmt) return fail("data before format");
            a.samples.resize(take / 2);
            for (std::size_t i = 0; i < a.samples.size(); ++i) a.samples[i] = std::int16_t(get16(b, body + 2 * i));
            a.samples.resize(a.samples.size() - a.samples.size() % std::size_t(a.channels));
            return a;
        }
        at = body + take + (take & 1);
    }
    return fail("no audio data");
}

std::optional<Audio> load_wav(const std::string& path, std::string* error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        if (error) *error = "can't open " + path;
        return std::nullopt;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    return parse_wav(ss.str(), error);
}

Audio convert(const Audio& a, int rate, int channels) {
    Audio o;
    o.rate = rate;
    o.channels = channels;
    if (a.samples.empty() || a.rate <= 0 || a.channels <= 0) return o;
    const std::size_t in_frames = a.samples.size() / std::size_t(a.channels);
    const auto out_frames = std::size_t(std::llround(double(in_frames) * rate / a.rate));
    o.samples.resize(out_frames * std::size_t(channels));
    auto sample = [&](std::size_t f, int ch) -> double {
        f = std::min(f, in_frames - 1);
        int c = std::min(ch, a.channels - 1);
        return a.samples[f * std::size_t(a.channels) + std::size_t(c)];
    };
    for (std::size_t f = 0; f < out_frames; ++f) {
        double pos = double(f) * a.rate / rate;
        auto i = std::size_t(pos);
        double fr = pos - double(i);
        for (int ch = 0; ch < channels; ++ch) {
            double v;
            if (a.channels == 2 && channels == 1)
                v = ((sample(i, 0) + sample(i, 1)) * (1 - fr) + (sample(i + 1, 0) + sample(i + 1, 1)) * fr) / 2;
            else
                v = sample(i, ch) * (1 - fr) + sample(i + 1, ch) * fr;
            o.samples[f * std::size_t(channels) + std::size_t(ch)] = std::int16_t(std::lround(v));
        }
    }
    return o;
}

// --- the composer ------------------------------------------------------------------

namespace {

enum class Bass { Whole, Half, Eighth, Pulse, Bounce };
enum class Drums { None, Soft, Pop, Drive, Big };

struct Mood {
    std::string_view name;
    const int* scale;     ///< 7 semitone steps from the root
    int bpm_lo, bpm_hi;
    int prog[2][4];       ///< chord roots as scale degrees; one is picked by seed
    Bass bass;
    int arp_div;          ///< arp notes per beat; 0 = none
    int arp[8];           ///< chord-tone indexes, -1 ends the pattern
    Drums drums;
    bool lead;
    int root;             ///< MIDI note of the key's root
    double bright;        ///< 0..1, how many overtones the pad has
};

constexpr int kMajor[7] = {0, 2, 4, 5, 7, 9, 11};
constexpr int kMinor[7] = {0, 2, 3, 5, 7, 8, 10};
constexpr int kDorian[7] = {0, 2, 3, 5, 7, 9, 10};
constexpr int kLydian[7] = {0, 2, 4, 6, 7, 9, 11};
constexpr int kMixo[7] = {0, 2, 4, 5, 7, 9, 10};

// tempos, progressions and patterns chosen for PlayPlay OS
constexpr Mood kMoodTable[] = {
    {"calm", kMajor, 66, 76, {{0, 5, 3, 4}, {0, 3, 5, 4}}, Bass::Whole, 2, {0, 1, 2, 3, 2, 1, -1}, Drums::None, true, 53, 0.35},
    {"warm", kMajor, 84, 94, {{0, 3, 4, 3}, {0, 5, 3, 4}}, Bass::Half, 2, {0, 2, 1, 2, -1}, Drums::Soft, true, 55, 0.45},
    {"bright", kLydian, 102, 114, {{0, 1, 4, 3}, {0, 4, 5, 1}}, Bass::Eighth, 2, {0, 1, 2, 3, -1}, Drums::Pop, true, 60, 0.7},
    {"news", kDorian, 106, 118, {{0, 6, 3, 4}, {0, 3, 6, 4}}, Bass::Eighth, 4, {0, 2, 1, 2, 0, 2, 1, 3}, Drums::Drive, false, 50, 0.6},
    {"urgent", kMinor, 124, 136, {{0, 5, 6, 4}, {0, 0, 5, 6}}, Bass::Pulse, 4, {0, 1, 2, 1, -1}, Drums::Drive, false, 52, 0.65},
    {"sports", kMixo, 120, 132, {{0, 6, 3, 0}, {0, 3, 6, 4}}, Bass::Eighth, 2, {0, 2, 3, 2, -1}, Drums::Big, true, 57, 0.8},
    {"upbeat", kMajor, 110, 122, {{0, 4, 5, 3}, {0, 3, 1, 4}}, Bass::Bounce, 2, {0, 2, 1, 3, -1}, Drums::Pop, true, 58, 0.6},
    {"solemn", kMinor, 52, 60, {{0, 3, 5, 4}, {0, 5, 3, 6}}, Bass::Whole, 1, {0, 1, 2, -1}, Drums::None, true, 48, 0.25},
    {"cinematic", kMinor, 70, 80, {{0, 5, 2, 6}, {0, 3, 5, 6}}, Bass::Pulse, 2, {0, 1, 2, 3, -1}, Drums::Soft, true, 50, 0.5},
    {"steady", kDorian, 96, 104, {{0, 3, 0, 4}, {0, 1, 3, 4}}, Bass::Eighth, 2, {0, 1, 2, 1, -1}, Drums::Soft, false, 53, 0.45},
    {"quirky", kMajor, 112, 124, {{0, 1, 3, 4}, {0, 5, 1, 4}}, Bass::Bounce, 4, {0, 3, 1, 2, -1}, Drums::Pop, true, 62, 0.55},
    {"night", kLydian, 58, 66, {{0, 4, 1, 0}, {0, 1, 4, 3}}, Bass::Whole, 1, {3, 2, 1, 0, -1}, Drums::None, true, 49, 0.3},
};

const Mood& find_mood(std::string_view name) {
    for (const auto& m : kMoodTable)
        if (m.name == name) return m;
    return kMoodTable[1];
}

struct Rng {
    std::uint32_t s;
    std::uint32_t next() {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
    double unit() { return double(next() >> 8) / double(1u << 24); } ///< [0, 1)
    double noise() { return unit() * 2 - 1; }
};

std::uint32_t mood_seed(std::string_view mood, std::uint32_t seed) {
    std::uint32_t h = 2166136261u ^ seed;
    for (char c : mood) h = (h ^ std::uint32_t(static_cast<unsigned char>(c))) * 16777619u;
    return h ? h : 1;
}

double midi_hz(double n) { return 440.0 * std::pow(2.0, (n - 69) / 12); }

/// A single-cycle table with the first `harm` harmonics at 1/n.
struct Table {
    static constexpr int N = 2048;
    std::vector<float> t = std::vector<float>(N + 1);
    explicit Table(int harm) {
        double peak = 0;
        std::vector<double> v(N);
        for (int i = 0; i < N; ++i) {
            double ph = 2 * std::numbers::pi * i / N;
            for (int h = 1; h <= harm; ++h) v[std::size_t(i)] += std::sin(ph * h) / h;
            peak = std::max(peak, std::abs(v[std::size_t(i)]));
        }
        for (int i = 0; i < N; ++i) t[std::size_t(i)] = float(v[std::size_t(i)] / peak);
        t[N] = t[0];
    }
    double at(double phase) const { // phase in cycles [0,1)
        double p = phase * N;
        auto i = std::size_t(p);
        double f = p - double(i);
        return t[i] * (1 - f) + t[i + 1] * f;
    }
};

/// Adds a note into the stereo buffer.
void add_note(std::vector<double>& buf, int rate, double start, double len, double hz, double amp,
              double pan, const Table& tab, double attack, double release, double decay = 0,
              double vibrato = 0) {
    const auto n0 = std::size_t(std::max(0.0, start) * rate);
    const std::size_t frames = buf.size() / 2;
    const auto n1 = std::min(frames, std::size_t((start + len + release) * rate));
    double phase = 0;
    const double l = std::cos(pan * std::numbers::pi / 2), r = std::sin(pan * std::numbers::pi / 2);
    for (std::size_t i = n0; i < n1; ++i) {
        double t = double(i - n0) / rate;
        double env = t < attack ? t / attack : 1.0;
        if (decay > 0) env *= std::exp(-t / decay);
        if (t > len) env *= std::max(0.0, 1 - (t - len) / release);
        double f = hz * (1 + vibrato * std::sin(2 * std::numbers::pi * 5.2 * t));
        phase += f / rate;
        phase -= std::floor(phase);
        double v = tab.at(phase) * env * amp;
        buf[2 * i] += v * l;
        buf[2 * i + 1] += v * r;
    }
}

void kick(std::vector<double>& buf, int rate, double at, double amp) {
    const auto n0 = std::size_t(at * rate);
    const std::size_t frames = buf.size() / 2;
    double phase = 0;
    for (std::size_t i = n0; i < std::min(frames, n0 + std::size_t(0.35 * rate)); ++i) {
        double t = double(i - n0) / rate;
        double f = 45 + 95 * std::exp(-t / 0.03);
        phase += f / rate;
        double v = std::sin(2 * std::numbers::pi * phase) * std::exp(-t / 0.12) * amp;
        buf[2 * i] += v;
        buf[2 * i + 1] += v;
    }
}

void noise_hit(std::vector<double>& buf, int rate, double at, double amp, double decay, double tone_hz,
               double pan, Rng& rng, bool high) {
    const auto n0 = std::size_t(at * rate);
    const std::size_t frames = buf.size() / 2;
    double prev = 0;
    const double l = std::cos(pan * std::numbers::pi / 2), r = std::sin(pan * std::numbers::pi / 2);
    for (std::size_t i = n0; i < std::min(frames, n0 + std::size_t(decay * 6 * rate)); ++i) {
        double t = double(i - n0) / rate;
        double n = rng.noise();
        double x = high ? n - prev : n; // a first difference takes out the lows
        prev = n;
        double v = x * std::exp(-t / decay);
        if (tone_hz > 0) v = v * 0.6 + 0.5 * std::sin(2 * std::numbers::pi * tone_hz * t) * std::exp(-t / (decay * 0.7));
        v *= amp;
        buf[2 * i] += v * l;
        buf[2 * i + 1] += v * r;
    }
}

} // namespace

int mood_tempo(std::string_view mood, std::uint32_t seed) {
    const Mood& m = find_mood(mood);
    Rng rng{mood_seed(mood, seed)};
    return m.bpm_lo + int(rng.next() % std::uint32_t(m.bpm_hi - m.bpm_lo + 1));
}

Audio compose(std::string_view mood_name, double seconds, std::uint32_t seed, int rate) {
    const Mood& m = find_mood(mood_name);
    Rng rng{mood_seed(m.name, seed)};
    const int bpm = m.bpm_lo + int(rng.next() % std::uint32_t(m.bpm_hi - m.bpm_lo + 1));
    const int (&prog)[4] = m.prog[rng.next() % 2];
    const int transpose = int(rng.next() % 3) - 1; // a little variety in key
    const double beat = 60.0 / bpm;
    const double bar = beat * 4;
    seconds = std::max(1.0, seconds);
    const auto frames = std::size_t(seconds * rate);
    std::vector<double> buf(frames * 2, 0.0);

    const Table pad(2 + int(m.bright * 8)), soft(3), pluck(5), sine(1);
    const int bars = int(std::ceil(seconds / bar));
    const double tail = std::min(2.0, seconds * 0.25); // the held last chord

    auto chord = [&](int degree) {
        std::array<int, 3> c{};
        for (int k = 0; k < 3; ++k) {
            int d = degree + 2 * k;
            c[std::size_t(k)] = m.scale[d % 7] + 12 * (d / 7);
        }
        return c;
    };
    const int root = m.root + transpose;

    for (int b = 0; b < bars; ++b) {
        const double t0 = b * bar;
        if (t0 >= seconds) break;
        const bool last = t0 + bar >= seconds - tail;
        const int degree = last ? 0 : prog[b % 4];
        auto c = chord(degree);
        const double len = last ? seconds - t0 : bar;

        // pad: the chord, slightly detuned left and right
        for (int k = 0; k < 3; ++k) {
            double hz = midi_hz(root + 12 + c[std::size_t(k)]);
            add_note(buf, rate, t0, len, hz * 0.998, 0.055, 0.25, pad, 0.25, 0.4);
            add_note(buf, rate, t0, len, hz * 1.002, 0.055, 0.75, pad, 0.25, 0.4);
        }
        // bass
        const double bhz = midi_hz(root - 12 + c[0]);
        auto bass_note = [&](double at, double l, double amp) { add_note(buf, rate, at, l, bhz, amp, 0.5, soft, 0.01, 0.06); };
        if (last) {
            bass_note(t0, len, 0.22);
        } else {
            switch (m.bass) {
            case Bass::Whole: bass_note(t0, bar * 0.95, 0.22); break;
            case Bass::Half:
                for (int h = 0; h < 2; ++h) bass_note(t0 + h * 2 * beat, beat * 1.8, 0.22);
                break;
            case Bass::Eighth:
                for (int e = 0; e < 8; ++e) bass_note(t0 + e * beat / 2, beat * 0.4, e % 2 ? 0.15 : 0.2);
                break;
            case Bass::Pulse:
                for (int e = 0; e < 4; ++e) bass_note(t0 + e * beat, beat * 0.6, 0.2);
                break;
            case Bass::Bounce:
                for (int e = 0; e < 4; ++e) {
                    bass_note(t0 + e * beat, beat * 0.3, 0.2);
                    add_note(buf, rate, t0 + e * beat + beat / 2, beat * 0.3, bhz * 2, 0.1, 0.5, soft, 0.01, 0.05);
                }
                break;
            }
        }
        // the broken-chord line
        if (m.arp_div > 0 && !last) {
            int steps = 4 * m.arp_div;
            int plen = 0;
            while (plen < 8 && m.arp[plen] >= 0) ++plen;
            for (int s = 0; s < steps; ++s) {
                int idx = m.arp[s % plen];
                int note = idx < 3 ? c[std::size_t(idx)] : c[0] + 12;
                double at = t0 + s * beat / m.arp_div;
                add_note(buf, rate, at, beat / m.arp_div, midi_hz(root + 24 + note), 0.07,
                         s % 2 ? 0.35 : 0.65, pluck, 0.004, 0.08, 0.22);
            }
        }
        // a simple tune on the chord tones, every other bar
        if (m.lead && !last && b % 2 == 1) {
            for (int s = 0; s < 4; ++s) {
                if (rng.next() % 3 == 0) continue;
                int note = c[rng.next() % 3] + 12 * int(rng.next() % 2);
                add_note(buf, rate, t0 + s * beat, beat * 0.9, midi_hz(root + 24 + note), 0.06, 0.5, sine,
                         0.03, 0.15, 0, 0.004);
            }
        }
        // drums
        if (m.drums != Drums::None && !last) {
            for (int st = 0; st < 16; ++st) {
                double at = t0 + st * beat / 4;
                bool k = false, sn = false, hat = false;
                switch (m.drums) {
                case Drums::Soft: k = st == 0 || st == 10; hat = st % 4 == 2; break;
                case Drums::Pop: k = st == 0 || st == 8 || st == 11; sn = st == 4 || st == 12; hat = st % 2 == 0; break;
                case Drums::Drive: k = st % 4 == 0; sn = st == 4 || st == 12; hat = true; break;
                case Drums::Big: k = st == 0 || st == 3 || st == 8 || st == 10; sn = st == 4 || st == 12; hat = st % 2 == 0; break;
                case Drums::None: break;
                }
                double soft_k = m.drums == Drums::Soft ? 0.6 : 1.0;
                if (k) kick(buf, rate, at, 0.45 * soft_k);
                if (sn) noise_hit(buf, rate, at, 0.18, 0.05, 190, 0.5, rng, false);
                if (hat) noise_hit(buf, rate, at, st % 4 == 0 ? 0.07 : 0.045, 0.012, 0, 0.62, rng, true);
            }
        }
    }

    // fade in briefly, fade out over the last second and a half
    const double fin = 0.02, fout = std::min(1.5, seconds / 3);
    for (std::size_t i = 0; i < frames; ++i) {
        double t = double(i) / rate, g = 1;
        if (t < fin) g = t / fin;
        if (t > seconds - fout) g *= std::max(0.0, (seconds - t) / fout);
        buf[2 * i] *= g;
        buf[2 * i + 1] *= g;
    }
    double peak = 1e-9;
    for (double v : buf) peak = std::max(peak, std::abs(v));
    const double gain = 0.89 / peak; // -1 dBFS
    Audio a;
    a.rate = rate;
    a.channels = 2;
    a.samples.resize(buf.size());
    for (std::size_t i = 0; i < buf.size(); ++i) a.samples[i] = clip16(buf[i] * gain);
    return a;
}

// --- the voice ---------------------------------------------------------------------

namespace {

/// The rate a piper voice speaks at, from the .onnx.json beside it.
int piper_rate(const std::string& model) {
    std::ifstream f(model + ".json");
    if (!f) return 22050;
    std::stringstream ss;
    ss << f.rdbuf();
    auto v = json::parse(ss.str());
    if (!v) return 22050;
    auto r = (*v)["audio"]["sample_rate"].as_int(22050);
    return r >= 8000 && r <= 96000 ? int(r) : 22050;
}

Audio louder(Audio a) {
    // the voice peaks at -3 dBFS
    int peak = 1;
    for (auto v : a.samples) peak = std::max(peak, std::abs(int(v)));
    double g = 0.708 * 32767.0 / peak;
    for (auto& v : a.samples) v = clip16(v * g / 32767.0);
    return a;
}

} // namespace

std::vector<std::string> kokoro_argv(const std::string& dir, const Voice& v, const std::string& text,
                                     const std::string& wav) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path d(dir);
    for (const char* f : {"model.onnx", "voices.bin", "tokens.txt"})
        if (!fs::is_regular_file(d / f, ec)) return {};
    if (!fs::is_directory(d / "espeak-ng-data", ec)) return {};
    int sid = 0;
    if (!v.name.empty()) {
        if (v.name.size() > 3 || v.name.find_first_not_of("0123456789") != std::string::npos) return {};
        sid = std::stoi(v.name);
    }
    char ls[32];
    std::snprintf(ls, sizeof ls, "%.3f", 1.0 / std::clamp(v.speed, Limits::speed_min, Limits::speed_max));
    std::vector<std::string> argv = {"sherpa-onnx-offline-tts",
                                     "--kokoro-model=" + (d / "model.onnx").string(),
                                     "--kokoro-voices=" + (d / "voices.bin").string(),
                                     "--kokoro-tokens=" + (d / "tokens.txt").string(),
                                     "--kokoro-data-dir=" + (d / "espeak-ng-data").string(),
                                     "--kokoro-length-scale=" + std::string(ls),
                                     "--num-threads=2",
                                     "--sid=" + std::to_string(sid),
                                     "--output-filename=" + wav};
    // Kokoro 1.0 reads words through its lexicons
    std::string lex;
    for (const char* f : {"lexicon-us-en.txt", "lexicon-gb-en.txt"})
        if (fs::is_regular_file(d / f, ec)) lex += (lex.empty() ? "" : ",") + (d / f).string();
    if (!lex.empty()) argv.push_back("--kokoro-lexicon=" + lex);
    argv.push_back("--");
    argv.push_back(text);
    return argv;
}

namespace {

/// Speaks with Kokoro into a private temporary file and reads it back.
std::optional<Audio> kokoro_speak(const std::string& dir, const Voice& v, const std::string& text,
                                  const edit::ai::Runner& run, std::string* err) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path base = fs::temp_directory_path(ec);
    if (ec) base = "/tmp";
    std::string tmpl = (base / "playplay-kokoro-XXXXXX").string();
    if (!::mkdtemp(tmpl.data())) {
        if (err) *err = "can't make a temporary folder";
        return std::nullopt;
    }
    const fs::path wav = fs::path(tmpl) / "voice.wav";
    auto argv = kokoro_argv(dir, v, text, wav.string());
    std::optional<Audio> out;
    if (argv.empty()) {
        if (err) *err = "the Kokoro voice files are not in " + dir;
    } else if (run(argv, {}, {}, 120000, err)) {
        std::ifstream f(wav, std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        std::string perr;
        if (auto a = parse_wav(ss.str(), &perr); a && !a->samples.empty()) out = std::move(*a);
        else if (err) *err = "unreadable output: " + perr;
    }
    fs::remove_all(tmpl, ec);
    return out;
}

} // namespace

Spoken speak(const std::string& text, const Voice& v, const edit::ai::Runner& run) {
    Spoken out;
    if (v.engine == "none") {
        out.error = "the voice is off";
        return out;
    }
    std::vector<std::string> tried;
    const bool want_piper = v.engine == "piper" || (v.engine == "auto" && !v.model.empty());
    if (want_piper) {
        std::string err;
        double scale = 1.0 / std::clamp(v.speed, Limits::speed_min, Limits::speed_max);
        char ls[32];
        std::snprintf(ls, sizeof ls, "%.3f", scale);
        auto raw = run({"piper", "--model", v.model, "--output-raw", "--length_scale", ls}, {}, text + "\n", 60000, &err);
        if (raw && raw->size() >= 2) {
            Audio a;
            a.rate = piper_rate(v.model);
            a.channels = 1;
            a.samples.resize(raw->size() / 2);
            std::memcpy(a.samples.data(), raw->data(), a.samples.size() * 2);
            out.ok = true;
            out.engine = "piper";
            out.audio = louder(convert(a));
            return out;
        }
        tried.push_back("piper: " + err);
        if (v.engine == "piper") {
            out.error = tried.back();
            return out;
        }
    }
    {
        const std::string dir = v.engine == "kokoro" && !v.model.empty() ? v.model : std::string(kKokoroDir);
        std::error_code ec;
        const bool want_kokoro = v.engine == "kokoro" ||
                                 (v.engine == "auto" && v.model.empty() &&
                                  std::filesystem::is_regular_file(std::filesystem::path(dir) / "model.onnx", ec));
        if (want_kokoro) {
            // an espeak voice name means nothing to Kokoro: use its first speaker
            Voice kv = v;
            if (v.engine == "auto") kv.name.clear();
            std::string err;
            if (auto a = kokoro_speak(dir, kv, text, run, &err)) {
                out.ok = true;
                out.engine = "kokoro";
                out.audio = louder(convert(*a));
                return out;
            }
            tried.push_back("kokoro: " + err);
            if (v.engine == "kokoro") {
                out.error = tried.back();
                return out;
            }
        }
    }
    {
        std::string err;
        int wpm = int(std::lround(165 * std::clamp(v.speed, Limits::speed_min, Limits::speed_max)));
        std::vector<std::string> argv = {"espeak-ng", "--stdin", "--stdout", "-s", std::to_string(wpm)};
        if (!v.name.empty()) {
            argv.push_back("-v");
            argv.push_back(v.name);
        }
        auto wav = run(argv, {}, text + "\n", 60000, &err);
        if (wav) {
            std::string perr;
            if (auto a = parse_wav(*wav, &perr); a && !a->samples.empty()) {
                out.ok = true;
                out.engine = "espeak";
                out.audio = louder(convert(*a));
                return out;
            }
            err = "unreadable output: " + perr;
        }
        tried.push_back("espeak-ng: " + err);
    }
    out.error = "no voice engine spoke";
    for (const auto& t : tried) out.error += "; " + t;
    return out;
}

// --- the mix -----------------------------------------------------------------------

double duck_db(std::string_view duck) noexcept {
    if (duck == "light") return -5;
    if (duck == "normal") return -10;
    if (duck == "strong") return -16;
    return 0;
}

Audio mix(const Audio& bed_in, const std::vector<Audio>& voice, const std::vector<double>& starts,
          double level_db, std::string_view duck, double total) {
    const int rate = 48000;
    const auto frames = std::size_t(std::max(0.0, total) * rate);
    std::vector<double> out(frames * 2, 0.0);
    // where somebody is speaking, with a short run-in and run-out
    std::vector<float> talk(frames, 0.f);
    for (std::size_t k = 0; k < voice.size() && k < starts.size(); ++k) {
        Audio v = voice[k].rate == rate && voice[k].channels == 2 ? voice[k] : convert(voice[k]);
        const auto at = std::size_t(std::max(0.0, starts[k]) * rate);
        const std::size_t n = v.samples.size() / 2;
        for (std::size_t i = 0; i < n && at + i < frames; ++i) {
            out[2 * (at + i)] += v.samples[2 * i] / 32768.0;
            out[2 * (at + i) + 1] += v.samples[2 * i + 1] / 32768.0;
            talk[at + i] = 1.f;
        }
    }
    // smooth the talk gate: 150 ms down, 400 ms back up
    {
        const double down = 1.0 / (0.15 * rate), up = 1.0 / (0.4 * rate);
        double g = 0;
        std::vector<float> lead(frames, 0.f);
        // look ahead so the bed is already down when the voice starts
        const auto ahead = std::size_t(0.15 * rate);
        for (std::size_t i = 0; i < frames; ++i) {
            float want = talk[i];
            if (want == 0.f && i + ahead < frames) want = talk[i + ahead];
            g = want > g ? std::min(1.0, g + down) : std::max(0.0, g - up);
            lead[i] = float(g);
        }
        talk.swap(lead);
    }
    if (!bed_in.samples.empty()) {
        Audio bed = bed_in.rate == rate && bed_in.channels == 2 ? bed_in : convert(bed_in);
        const double base = std::pow(10.0, level_db / 20);
        const double dip = std::pow(10.0, duck_db(duck) / 20);
        const std::size_t n = std::min(frames, bed.samples.size() / 2);
        for (std::size_t i = 0; i < n; ++i) {
            double g = base * (1 - talk[i] * (1 - dip));
            out[2 * i] += bed.samples[2 * i] / 32768.0 * g;
            out[2 * i + 1] += bed.samples[2 * i + 1] / 32768.0 * g;
        }
    }
    Audio a;
    a.rate = rate;
    a.channels = 2;
    a.samples.resize(out.size());
    for (std::size_t i = 0; i < out.size(); ++i) a.samples[i] = clip16(std::tanh(out[i])); // a soft limit, never a hard clip
    return a;
}

} // namespace playplay::spot
