// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/show/episode.hpp"
#include "playplay/show/callin.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

namespace playplay::show {

namespace fs = std::filesystem;

namespace {

constexpr int kEpRate = 48000;

void fail(std::string* e, const std::string& m) {
    if (e)
        *e = m;
}

double clampd(double v, double lo, double hi) { return std::clamp(v, lo, hi); }

std::string lower(std::string s) {
    for (char& c : s)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

/// A spoken clip as 48 kHz mono.
std::optional<std::vector<float>> to_48k_mono(const WavClip& c, std::string* error) {
    if (c.rate <= 0 || c.channels <= 0) {
        fail(error, "the voice gave back no audio");
        return std::nullopt;
    }
    std::vector<float> mono(c.frames());
    for (std::size_t i = 0; i < mono.size(); ++i) {
        float v = 0;
        for (int ch = 0; ch < c.channels; ++ch)
            v += c.samples[i * std::size_t(c.channels) + std::size_t(ch)];
        mono[i] = v / float(c.channels);
    }
    if (c.rate == kEpRate)
        return mono;
    Resampler r(c.rate, kEpRate);
    if (!r.ok()) {
        fail(error, "the voice is at " + std::to_string(c.rate) + " Hz, which doesn't divide into 48 kHz");
        return std::nullopt;
    }
    std::vector<float> out;
    out.reserve(mono.size() * std::size_t(std::max(1, kEpRate / c.rate)) + 64);
    r.process(mono.data(), mono.size(), out);
    return out;
}

/// Down to a phone line's 8 kHz and back, with a little of a phone's
/// hardness (a soft clip).
std::vector<float> phone_line(const std::vector<float>& in) {
    Resampler down(kEpRate, 8000), up(8000, kEpRate);
    std::vector<float> n8, out;
    down.process(in.data(), in.size(), n8);
    float hp = 0, prev = 0;
    for (float& v : n8) {
        hp = 0.92f * (hp + v - prev); // take the low end out (about 300 Hz)
        prev = v;
        v = std::tanh(hp * 1.6f) / 1.6f * 1.25f;
    }
    out.reserve(in.size() + 64);
    up.process(n8.data(), n8.size(), out);
    out.resize(in.size(), 0.0f);
    return out;
}

/// Leading and trailing near-silence off a spoken clip (the voice engines
/// leave some), keeping 20 ms.
void trim(std::vector<float>& v) {
    const float floor = 0.003f;
    std::size_t a = 0, b = v.size();
    while (a < b && std::abs(v[a]) < floor)
        ++a;
    while (b > a && std::abs(v[b - 1]) < floor)
        --b;
    const std::size_t keep = kEpRate / 50;
    a = a > keep ? a - keep : 0;
    b = std::min(v.size(), b + keep);
    v = std::vector<float>(v.begin() + std::ptrdiff_t(a), v.begin() + std::ptrdiff_t(b));
}

} // namespace

std::optional<Episode> episode_from_json(const json::Value& v, std::string* error) {
    if (!v.is_object()) {
        fail(error, "an episode is a JSON object");
        return std::nullopt;
    }
    Episode ep;
    ep.id = v["episode_id"].str();
    ep.title = v["title"].str(ep.id);
    ep.base_scene = v["base_scene"].str();
    ep.monitor_stem = v["monitor_stem"].str();
    ep.head = clampd(v["head"].as_number(1.0), 0, 60);
    ep.tail = clampd(v["tail"].as_number(2.0), 0, 60);
    ep.gap = clampd(v["gap"].as_number(0.35), 0, 10);
    ep.auto_cut = v["auto_cut"].as_bool(true);
    ep.monitor_camera = v["monitor_camera"].str();
    if (ep.id.empty()) {
        fail(error, "the episode needs an episode_id");
        return std::nullopt;
    }
    for (const auto& [id, c] : v["cast"].members()) {
        CastMember m;
        m.id = id;
        if (id.empty() || id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos) {
            fail(error, "cast ids are lower-case letters, digits and _ (\"" + id + "\")");
            return std::nullopt;
        }
        m.name = c["name"].str(id);
        m.rig = c["rig"].str();
        m.camera = c["camera"].str();
        m.kokoro = int(std::clamp<std::int64_t>(c["kokoro"].as_int(0), 0, 999));
        m.espeak = c["espeak"].str("en-us");
        m.speed = clampd(c["speed"].as_number(1.0), 0.5, 2.0);
        m.pan = clampd(c["pan"].as_number(0), -1, 1);
        m.gain_db = clampd(c["gain_db"].as_number(0), -40, 12);
        m.phone = c["phone"].as_bool(false);
        m.bus = c["bus"].str("program");
        if (m.bus != "program" && m.bus != "talkback") {
            fail(error, id + "'s bus is program or talkback");
            return std::nullopt;
        }
        ep.cast[id] = std::move(m);
    }
    if (ep.cast.empty()) {
        fail(error, "the episode has no cast");
        return std::nullopt;
    }
    for (const auto& [name, c] : v["cameras"].members()) {
        CameraCue k;
        k.name = name;
        k.x = clampd(c["x"].as_number(0.5), 0, 1);
        k.y = clampd(c["y"].as_number(0.5), 0, 1);
        k.zoom = clampd(c["zoom"].as_number(1.0), 1, 8);
        ep.cameras[name] = k;
    }
    for (const auto& [id, m] : ep.cast)
        if (!m.camera.empty() && !ep.cameras.count(m.camera)) {
            fail(error, id + "'s camera " + m.camera + " isn't one of the episode's cameras");
            return std::nullopt;
        }
    if (!v["beats"].is_array() || v["beats"].size() == 0) {
        fail(error, "the episode has no beats");
        return std::nullopt;
    }
    ep.beats = v["beats"];
    return ep;
}

std::optional<Episode> load_episode(const std::string& path, std::string* error) {
    std::ifstream f(path);
    if (!f) {
        fail(error, "can't open " + path);
        return std::nullopt;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    auto v = json::parse(ss.str());
    if (!v) {
        fail(error, path + " isn't JSON");
        return std::nullopt;
    }
    auto ep = episode_from_json(*v, error);
    if (ep && !ep->base_scene.empty() && fs::path(ep->base_scene).is_relative())
        ep->base_scene = (fs::path(path).parent_path() / ep->base_scene).lexically_normal().string();
    return ep;
}

std::optional<Production> produce(const Episode& ep, const Scene& base, const SpeakFn& speak, std::string* error) {
    Production p;
    p.scene = base;
    p.scene.name = ep.title;
    p.scene.cg.clear();
    p.scene.cameras.clear();
    const double fps = double(base.fps_num) / double(base.fps_den);
    auto frame_of = [&](double t) { return std::uint64_t(std::llround(std::max(0.0, t) * fps)); };

    // Which rig each cast member drives.
    std::map<std::string, std::size_t> rig_of;
    for (const auto& [id, m] : ep.cast) {
        if (m.rig.empty())
            continue;
        bool found = false;
        for (std::size_t i = 0; i < p.scene.rigs.size(); ++i)
            if (lower(p.scene.rigs[i].name) == lower(m.rig)) {
                p.scene.rigs[i].stem = id;
                p.scene.rigs[i].states.clear();
                p.scene.rigs[i].states.push_back({0, RigState::Listening});
                rig_of[id] = i;
                found = true;
            }
        if (!found) {
            fail(error, id + "'s rig " + m.rig + " isn't in the base scene");
            return std::nullopt;
        }
    }
    if (!ep.monitor_stem.empty())
        p.scene.monitor.meter_stem = ep.monitor_stem;

    // Clips placed on each voice's track: start sample and samples.
    struct Placed {
        std::string who;
        std::size_t start;
        std::vector<float> pcm;
        std::size_t line;
    };
    std::vector<Placed> placed;
    double t = ep.head;           // where the next line starts
    double last_start = t;        // the line before's start, for cut-ins
    std::string cam_now;
    bool auto_cut = ep.auto_cut;
    auto cut_to = [&](const std::string& name, double at, std::uint32_t ease) -> bool {
        auto it = ep.cameras.find(name);
        if (it == ep.cameras.end()) {
            fail(error, "no camera called " + name);
            return false;
        }
        if (name == cam_now)
            return true;
        CameraCue k = it->second;
        k.frame = frame_of(at);
        k.ease_frames = ease;
        // A later cue at the same frame wins.
        while (!p.scene.cameras.empty() && p.scene.cameras.back().frame >= k.frame)
            p.scene.cameras.pop_back();
        p.scene.cameras.push_back(k);
        cam_now = name;
        ProducedEvent e;
        e.frame = k.frame;
        e.type = "CAMERA_CUT";
        e.who = "director";
        e.data["cam"] = name;
        e.data["cut"] = ease ? "EASE" : "HARD";
        p.events.push_back(std::move(e));
        return true;
    };
    struct PendingCg {
        CgCue cue;
        double seconds;
    };
    std::vector<PendingCg> pending_cg; // shown when the next line starts
    auto place_cg = [&](double at) {
        for (auto& c : pending_cg) {
            c.cue.in_frame = frame_of(at);
            c.cue.out_frame = c.seconds > 0 ? frame_of(at + c.seconds) : 0;
            p.scene.cg.push_back(std::move(c.cue));
        }
        pending_cg.clear();
    };

    std::size_t n_beat = 0;
    for (const json::Value& b : ep.beats.items()) {
        ++n_beat;
        const std::string where = "beat " + std::to_string(n_beat);
        if (b["pause"].is_number()) {
            t += clampd(b["pause"].as_number(0), 0, 600);
            continue;
        }
        if (!b["cam"].str().empty() && b["say"].str().empty()) {
            const std::string c = b["cam"].str();
            if (c == "auto") {
                auto_cut = true;
                continue;
            }
            auto_cut = false;
            const double ease = clampd(b["ease"].as_number(0), 0, 30);
            if (!cut_to(c, t, std::uint32_t(std::llround(ease * fps))))
                return std::nullopt;
            continue;
        }
        if (!b["cg"].str().empty()) {
            const std::string kind = b["cg"].str();
            auto g = cg::preset(kind, base.width, base.height);
            if (!g) {
                fail(error, where + ": no graphic called " + kind);
                return std::nullopt;
            }
            PendingCg c;
            c.cue.graphic = std::move(*g);
            for (const auto& [k, fv] : b["fields"].members())
                c.cue.fields[k] = fv.str();
            c.seconds = clampd(b["seconds"].as_number(5), 0, 36000);
            if (b["now"].as_bool(false)) {
                c.cue.in_frame = frame_of(t);
                c.cue.out_frame = c.seconds > 0 ? frame_of(t + c.seconds) : 0;
                p.scene.cg.push_back(std::move(c.cue));
            } else {
                pending_cg.push_back(std::move(c));
            }
            ProducedEvent e;
            e.frame = frame_of(t);
            e.type = "CG";
            e.who = "director";
            e.data["template"] = kind;
            p.events.push_back(std::move(e));
            continue;
        }
        if (!b["enter"].str().empty() || !b["exit"].str().empty()) {
            // Someone walks on or off, or rings in on the monitor or hangs up.
            const bool in = !b["enter"].str().empty();
            const std::string id = in ? b["enter"].str() : b["exit"].str();
            std::size_t idx = p.scene.rigs.size();
            if (auto r = rig_of.find(id); r != rig_of.end())
                idx = r->second;
            else
                for (std::size_t i = 0; i < p.scene.rigs.size(); ++i)
                    if (lower(p.scene.rigs[i].name) == lower(id))
                        idx = i;
            if (idx == p.scene.rigs.size()) {
                fail(error, where + ": no rig for " + id + " to " + (in ? "enter" : "exit"));
                return std::nullopt;
            }
            Rig& rig = p.scene.rigs[idx];
            PresenceCue c;
            c.frame = frame_of(t);
            c.here = in;
            c.place = b["place"].str(rig.place);
            if (c.place != "stage" && c.place != "monitor") {
                fail(error, where + ": place is stage or monitor");
                return std::nullopt;
            }
            rig.presence.push_back(c);
            ProducedEvent e;
            e.frame = c.frame;
            e.type = in ? "ENTER" : "EXIT";
            e.who = id;
            e.data["place"] = c.place;
            p.events.push_back(std::move(e));
            continue;
        }
        if (!b["event"].str().empty()) {
            ProducedEvent e;
            e.frame = frame_of(t);
            e.type = b["event"].str();
            e.who = b["who"].str("director");
            if (b["data"].is_object())
                e.data = b["data"];
            p.events.push_back(std::move(e));
            continue;
        }
        const std::string who = b["say"].str();
        const std::string text = b["text"].str();
        if (who.empty() || text.empty()) {
            fail(error, where + " is not a line, a pause, a camera, a graphic, an entrance, an exit or an event");
            return std::nullopt;
        }
        auto cm = ep.cast.find(who);
        if (cm == ep.cast.end()) {
            fail(error, where + ": " + who + " isn't in the cast");
            return std::nullopt;
        }
        std::string err;
        auto clip = speak(cm->second, text, &err);
        if (!clip) {
            fail(error, where + " (" + who + "): " + err);
            return std::nullopt;
        }
        auto pcm = to_48k_mono(*clip, &err);
        if (!pcm) {
            fail(error, where + " (" + who + "): " + err);
            return std::nullopt;
        }
        trim(*pcm);
        if (cm->second.phone)
            pcm = phone_line(*pcm);
        const float g = float(std::pow(10.0, cm->second.gain_db / 20.0));
        for (float& s : *pcm)
            s *= g;

        // Where it starts: after the gap, or over the line before.
        double start = t + (b["after"].is_number() ? clampd(b["after"].as_number(0), 0, 60) : ep.gap);
        if (b["cut_in"].is_number() && !p.lines.empty()) {
            start = last_start + clampd(b["cut_in"].as_number(0), 0, 600);
            ProducedLine& prev = p.lines.back();
            if (start < prev.end) {
                // Cut the line before at that point, with a 5 ms fade, as the
                // live bridge does.
                Placed& pv = placed.back();
                const std::size_t cut = std::size_t(std::llround(start * kEpRate));
                const std::size_t fade = kEpRate / 200;
                if (cut > pv.start && cut - pv.start < pv.pcm.size()) {
                    const std::size_t at = cut - pv.start;
                    for (std::size_t i = 0; i < fade && at + i < pv.pcm.size(); ++i)
                        pv.pcm[at + i] *= float(fade - i) / float(fade);
                    pv.pcm.resize(std::min(pv.pcm.size(), at + fade));
                }
                prev.end = start;
                prev.cut_off = true;
                t = start; // the rest of the cut line never happens
                if (auto r = rig_of.find(prev.who); r != rig_of.end()) {
                    // The host stops talking at the cut and stays put out
                    // until their next line.
                    auto& sts = p.scene.rigs[r->second].states;
                    const std::uint64_t cf = frame_of(start);
                    sts.erase(std::remove_if(sts.begin(), sts.end(), [&](const RigCue& c) { return c.frame > cf; }),
                              sts.end());
                    auto s = rig_state_from_name(b["annoys"].str("listening_annoyed"));
                    if (!s) {
                        fail(error, where + ": annoys names a state that doesn't exist");
                        return std::nullopt;
                    }
                    sts.push_back({cf, *s});
                }
                ProducedEvent e;
                e.frame = frame_of(start);
                e.type = "BARGE_IN";
                e.who = who;
                e.data["host"] = prev.who;
                p.events.push_back(std::move(e));
            }
        }
        const double len = double(pcm->size()) / kEpRate;
        place_cg(start);
        const std::string cam = b["cam"].str();
        if (!cam.empty()) {
            if (!cut_to(cam, start, 0))
                return std::nullopt;
        } else if (auto_cut) {
            // Cut to whoever talks, where they are: their own shot on the
            // stage, the monitor's shot on a call, and no cut for a voice
            // that isn't on the set at all.
            std::string shot = cm->second.camera;
            if (auto r = rig_of.find(who); r != rig_of.end()) {
                const PresenceCue at = p.scene.rigs[r->second].presence_at(frame_of(start));
                if (!at.here)
                    shot.clear();
                else if (at.place == "monitor" && !ep.monitor_camera.empty())
                    shot = ep.monitor_camera;
            }
            if (!shot.empty() && !cut_to(shot, start, 0))
                return std::nullopt;
        }
        if (auto r = rig_of.find(who); r != rig_of.end()) {
            p.scene.rigs[r->second].states.push_back({frame_of(start), RigState::Talking});
            p.scene.rigs[r->second].states.push_back({frame_of(start + len) + 1, RigState::Listening});
        }
        // Feelings: the line's mood moves the speaker's face and hands for
        // the line and a beat after; a reaction does the same to a listener.
        auto feel = [&](Rig& rig, const std::string& mood, double level, double from, double until) {
            const auto e = emotion_from_name(mood);
            if (!e)
                return false;
            const std::uint64_t f0 = frame_of(from);
            auto& em = rig.emotions;
            em.erase(std::remove_if(em.begin(), em.end(), [&](const EmotionCue& c) { return c.frame >= f0; }),
                     em.end());
            em.push_back({f0, *e, std::clamp(level, 0.0, 1.5), 0});
            em.push_back({frame_of(until), Emotion::Mood, 1.0, 0});
            return true;
        };
        auto gesture = [&](Rig& rig, const std::string& name, double from) {
            const auto gs = gesture_from_name(name);
            if (!gs)
                return false;
            rig.gestures.push_back({frame_of(from), *gs, 0});
            return true;
        };
        if (auto r = rig_of.find(who); r != rig_of.end()) {
            Rig& rig = p.scene.rigs[r->second];
            if (!b["mood"].str().empty() &&
                !feel(rig, b["mood"].str(), b["mood_level"].as_number(1.0), start, start + len + 1.5)) {
                fail(error, where + ": no emotion called \"" + b["mood"].str() + "\"");
                return std::nullopt;
            }
            if (!b["gesture"].str().empty() && !gesture(rig, b["gesture"].str(), start)) {
                fail(error, where + ": no gesture called \"" + b["gesture"].str() + "\"");
                return std::nullopt;
            }
        }
        for (const auto& [rid, st] : b["react"].members()) {
            auto r = rig_of.find(rid);
            if (r == rig_of.end()) {
                fail(error, where + ": react names a rig that doesn't exist (" + rid + ")");
                return std::nullopt;
            }
            Rig& rig = p.scene.rigs[r->second];
            const double until = std::max(start + 3.0, start + len + 0.5);
            // A reaction is a listening state, an emotion, or both with a gesture.
            std::string state = st.str(), mood = st.str(), hand;
            double level = 1.0;
            if (st.is_object()) {
                state = st["state"].str();
                mood = st["mood"].str();
                level = st["level"].as_number(1.0);
                hand = st["gesture"].str();
            }
            bool ok = !state.empty() || !mood.empty() || !hand.empty();
            if (auto s = rig_state_from_name(state); !state.empty() && s) {
                rig.states.push_back({frame_of(start), *s});
                if (mood == state)
                    mood.clear();
            } else if (st.is_object() && !state.empty()) {
                ok = false;
            }
            if (!mood.empty() && !feel(rig, mood, level, start, until))
                ok = false;
            if (!hand.empty() && !gesture(rig, hand, start))
                ok = false;
            if (!ok) {
                fail(error, where + ": react for " + rid + " names a state, emotion or gesture that doesn't exist");
                return std::nullopt;
            }
        }
        ProducedLine line{who, text, start, start + len, false};
        p.lines.push_back(line);
        placed.push_back({who, std::size_t(std::llround(start * kEpRate)), std::move(*pcm), p.lines.size() - 1});
        ProducedEvent e;
        e.frame = frame_of(start);
        e.type = "LINE";
        e.who = who;
        e.data["text"] = text;
        p.events.push_back(std::move(e));
        last_start = start;
        t = std::max(t, start + len);
    }
    place_cg(t);
    if (p.lines.empty()) {
        fail(error, "the episode has no lines");
        return std::nullopt;
    }
    for (const ProducedLine& l : p.lines)
        t = std::max(t, l.end);
    p.seconds = t + ep.tail;
    // Graphics still up at the end come off with it.
    const std::uint64_t frames = frame_of(p.seconds);
    p.scene.frames = frames;
    for (Rig& r : p.scene.rigs) {
        std::stable_sort(r.states.begin(), r.states.end(),
                         [](const RigCue& a, const RigCue& b) { return a.frame < b.frame; });
        std::stable_sort(r.emotions.begin(), r.emotions.end(),
                         [](const EmotionCue& a, const EmotionCue& b) { return a.frame < b.frame; });
        std::stable_sort(r.gestures.begin(), r.gestures.end(),
                         [](const GestureCue& a, const GestureCue& b) { return a.frame < b.frame; });
        std::stable_sort(r.presence.begin(), r.presence.end(),
                         [](const PresenceCue& a, const PresenceCue& b) { return a.frame < b.frame; });
    }
    std::stable_sort(p.events.begin(), p.events.end(),
                     [](const ProducedEvent& a, const ProducedEvent& b) { return a.frame < b.frame; });

    // The stems and the program mix.
    const std::size_t total = std::size_t(std::llround(p.seconds * kEpRate));
    for (const auto& [id, m] : ep.cast)
        p.stems[id].assign(total, 0.0f);
    for (const Placed& pl : placed) {
        auto& st = p.stems[pl.who];
        for (std::size_t i = 0; i < pl.pcm.size() && pl.start + i < total; ++i)
            st[pl.start + i] += pl.pcm[i];
    }
    // A monitor stem that isn't a cast member shows the phone lines.
    if (!ep.monitor_stem.empty() && !ep.cast.count(ep.monitor_stem)) {
        auto& mon = p.stems[ep.monitor_stem];
        mon.assign(total, 0.0f);
        for (const auto& [id, m] : ep.cast)
            if (m.phone)
                for (std::size_t i = 0; i < total; ++i)
                    mon[i] += p.stems[id][i];
    }
    p.program.assign(total * 2, 0.0f);
    for (const auto& [id, m] : ep.cast) {
        if (m.bus != "program")
            continue;
        const double a = (m.pan + 1) * 0.25 * 3.14159265358979; // equal power
        const float l = float(std::cos(a) * std::sqrt(2.0)), r = float(std::sin(a) * std::sqrt(2.0));
        const auto& st = p.stems[id];
        for (std::size_t i = 0; i < total; ++i) {
            p.program[2 * i] += st[i] * l * 0.7071f;
            p.program[2 * i + 1] += st[i] * r * 0.7071f;
        }
    }
    for (float& s : p.program)
        if (std::abs(s) > 0.89f) // a gentle limiter above -1 dB
            s = std::copysign(0.89f + 0.1f * std::tanh((std::abs(s) - 0.89f) * 10.0f), s);
    return p;
}

bool write_production(const Production& p, const std::string& dir, std::string* error) {
    std::error_code ec;
    fs::create_directories(fs::path(dir) / "stems", ec);
    if (ec) {
        fail(error, "can't make " + dir + ": " + ec.message());
        return false;
    }
    auto fresh = [&](const fs::path& f) {
        if (fs::exists(f, ec)) {
            fail(error, f.string() + " is there already");
            return false;
        }
        return true;
    };
    for (const auto& [id, pcm] : p.stems) {
        const fs::path f = fs::path(dir) / "stems" / (id + "_iso.wav");
        if (!fresh(f))
            return false;
        WavWriter w;
        if (!w.open(f.string(), kEpRate, 1, 0, id + " ISO", error) || !w.write(pcm.data(), pcm.size()) || !w.close())
            return false;
    }
    {
        const fs::path f = fs::path(dir) / "bus_tx_main.wav";
        if (!fresh(f))
            return false;
        WavWriter w;
        if (!w.open(f.string(), kEpRate, 2, 0, "BUS_TX_MAIN", error) ||
            !w.write(p.program.data(), p.program.size() / 2) || !w.close())
            return false;
    }
    auto write_text = [&](const char* name, const std::string& text) {
        const fs::path f = fs::path(dir) / name;
        if (!fresh(f))
            return false;
        std::ofstream o(f);
        o << text;
        if (!o) {
            fail(error, "can't write " + f.string());
            return false;
        }
        return true;
    };
    if (!write_text("scene.json", json::dump(scene_to_json(p.scene), 2) + "\n"))
        return false;
    json::Value lines = json::Value::array();
    for (const ProducedLine& l : p.lines) {
        json::Value o = json::Value::object();
        o["who"] = l.who;
        o["text"] = l.text;
        o["start"] = std::round(l.start * 1000) / 1000;
        o["end"] = std::round(l.end * 1000) / 1000;
        if (l.cut_off)
            o["cut_off"] = true;
        lines.push(std::move(o));
    }
    if (!write_text("lines.json", json::dump(lines, 2) + "\n"))
        return false;
    std::string ev;
    for (const ProducedEvent& e : p.events) {
        json::Value o = json::Value::object();
        o["frame_index"] = std::int64_t(e.frame);
        o["type"] = e.type;
        o["who"] = e.who;
        o["data"] = e.data;
        ev += json::dump(o) + "\n";
    }
    return write_text("events.jsonl", ev);
}

} // namespace playplay::show
