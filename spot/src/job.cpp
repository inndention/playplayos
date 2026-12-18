// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// A spot job: its stages, what each one needs, and the folder it keeps.
#include "playplay/sched/sched.hpp"
#include "playplay/spot/spot.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <sstream>

namespace fs = std::filesystem;

namespace playplay::spot {

std::string fingerprint(std::string_view s) {
    std::uint64_t h = 1469598103934665603ULL;
    for (char c : s) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
    char buf[20];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
    return buf;
}

std::string slug(std::string_view s) {
    std::string out;
    for (char c : s) {
        if (std::isalnum(static_cast<unsigned char>(c))) out += char(std::tolower(static_cast<unsigned char>(c)));
        else if (!out.empty() && out.back() != '-') out += '-';
        if (out.size() >= 40) break;
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    return out.empty() ? "spot" : out;
}

const char* to_string(Stage s) noexcept {
    switch (s) {
    case Stage::Material: return "material";
    case Stage::Script: return "script";
    case Stage::Voice: return "voice";
    case Stage::Music: return "music";
    case Stage::Look: return "look";
    case Stage::Finish: return "finish";
    case Stage::Review: return "review";
    case Stage::Airing: return "airing";
    }
    return "?";
}

const char* stage_label(Stage s) noexcept {
    switch (s) {
    case Stage::Material: return "Brief";
    case Stage::Script: return "Script and scenes";
    case Stage::Voice: return "Voice";
    case Stage::Music: return "Music";
    case Stage::Look: return "Look";
    case Stage::Finish: return "Put together";
    case Stage::Review: return "Review";
    case Stage::Airing: return "Airing";
    }
    return "?";
}

const char* to_string(State s) noexcept {
    switch (s) {
    case State::Blocked: return "blocked";
    case State::Ready: return "ready";
    case State::Done: return "done";
    case State::Stale: return "stale";
    case State::Failed: return "failed";
    case State::Waiting: return "waiting";
    case State::Void: return "void";
    }
    return "?";
}

namespace {

int idx(Stage s) { return static_cast<int>(s); }

std::vector<Stage> deps(Stage s) {
    switch (s) {
    case Stage::Material: return {};
    case Stage::Script: return {Stage::Material};
    case Stage::Voice:
    case Stage::Music:
    case Stage::Look: return {Stage::Script};
    case Stage::Finish: return {Stage::Voice, Stage::Music, Stage::Look};
    case Stage::Review: return {Stage::Finish};
    case Stage::Airing: return {Stage::Review};
    }
    return {};
}

std::string num(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.3f", v);
    return b;
}

std::string read_file(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool write_file(const std::string& p, const std::string& data) {
    std::string tmp = p + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f || !f.write(data.data(), std::streamsize(data.size()))) return false;
    }
    std::error_code ec;
    fs::rename(tmp, p, ec);
    return !ec;
}

} // namespace

Job::Job(std::string folder, Brief b) : folder_(std::move(folder)), brief_(std::move(b)) {}

std::string Job::project_path() const { return folder_ + "/spot.starproj"; }
std::string Job::mix_path() const { return folder_ + "/mix.wav"; }
std::string Job::music_path() const { return folder_ + "/music.wav"; }
std::string Job::scene_path(int i) const {
    char b[32];
    std::snprintf(b, sizeof b, "/scene-%02d.png", i + 1);
    return folder_ + b;
}
std::string Job::voice_path(int i) const {
    char b[32];
    std::snprintf(b, sizeof b, "/voice-%02d.wav", i + 1);
    return folder_ + b;
}
std::string Job::asset_id() const { return "spot-" + slug(brief_.name); }
double Job::voice_seconds(int i) const {
    return i >= 0 && std::size_t(i) < voice_len_.size() ? voice_len_[std::size_t(i)] : 0;
}

std::string Job::script_fp() const { return fingerprint(json::dump(to_json(script_)["scenes"])); }

std::string Job::fp(Stage s) const {
    const Brief& b = brief_;
    switch (s) {
    case Stage::Material: return fingerprint(json::dump(to_json(b)));
    case Stage::Script: {
        std::string k = b.kind + "|" + b.name + "|" + b.headline + "|" + b.action + "|" + b.contact + "|" +
                        std::to_string(b.seconds) + "|" + b.writer + "|" + b.route + "|" + num(b.voice.speed);
        for (const auto& p : b.points) k += "|" + p;
        return fingerprint(k);
    }
    case Stage::Voice:
        return fingerprint(script_fp() + "|" + b.voice.engine + "|" + b.voice.name + "|" + b.voice.model + "|" +
                           num(b.voice.speed));
    case Stage::Music:
        return fingerprint(std::to_string(b.seconds) + "|" + b.mood + "|" + std::to_string(b.seed) + "|" +
                           b.music.source + "|" + b.music.file);
    case Stage::Look: {
        json::Value lo = to_json(b)["look"];
        return fingerprint(script_fp() + "|" + b.aspect + "|" + json::dump(lo));
    }
    case Stage::Finish:
        return fingerprint(done_[idx(Stage::Voice)] + done_[idx(Stage::Music)] + done_[idx(Stage::Look)] + "|" +
                           std::to_string(b.seconds) + "|" + num(b.music.level_db) + "|" + b.music.duck + "|" +
                           b.name + "|" + (b.look.dip ? "dip" : "cut"));
    case Stage::Review: return done_[idx(Stage::Finish)];
    case Stage::Airing: return done_[idx(Stage::Review)] + "|" + b.kind + "|" + asset_id();
    }
    return {};
}

StageInfo Job::info(Stage s) const {
    StageInfo out;
    if (s == Stage::Material) {
        auto problems = validate(brief_);
        if (problems.empty()) {
            out.state = State::Done;
            out.note = brief_.name + ", " + std::to_string(brief_.seconds) + " s";
        } else {
            out.state = State::Blocked;
            out.note = problems.front();
        }
        return out;
    }
    for (Stage d : deps(s)) {
        if (info(d).state != State::Done) {
            out.state = State::Blocked;
            out.note = std::string("waiting on ") + stage_label(d);
            return out;
        }
    }
    const std::string now = fp(s);
    const std::string& done = done_[std::size_t(idx(s))];
    if (s == Stage::Review) {
        if (!done.empty() && done == now) {
            out.state = State::Done;
            out.note = "approved" + (approved_by_.empty() ? std::string() : " by " + approved_by_);
        } else if (!done.empty()) {
            out.state = State::Void;
            out.note = "changed after it was approved; approve it again";
        } else {
            out.state = State::Waiting;
            out.note = changes_.empty() ? "ready to review" : "changes asked: " + changes_;
        }
        return out;
    }
    if (!failed_[std::size_t(idx(s))].empty() && done != now) {
        out.state = State::Failed;
        out.note = failed_[std::size_t(idx(s))];
        return out;
    }
    if (done.empty()) out.state = State::Ready;
    else if (done == now) out.state = State::Done;
    else {
        out.state = State::Stale;
        out.note = "an input changed since it ran";
    }
    if (out.state == State::Done) {
        switch (s) {
        case Stage::Script:
            out.note = std::to_string(script_.scenes.size()) + " scenes by " + script_.written_by;
            if (!script_.notes.empty()) out.note += "; " + script_.notes.front();
            break;
        case Stage::Voice: {
            double t = std::accumulate(voice_len_.begin(), voice_len_.end(), 0.0);
            out.note = voice_engine_.empty() ? (brief_.voice.engine == "none" ? std::string("voice off") : std::string("no voice engine found, so no narration")) : num(t).substr(0, num(t).size() - 2) + " s spoken (" + voice_engine_ + ")";
            break;
        }
        case Stage::Music:
            out.note = brief_.music.source == "none" ? "no music"
                       : brief_.music.source == "file" ? "from " + fs::path(brief_.music.file).filename().string()
                                                       : brief_.mood + ", " + std::to_string(mood_tempo(brief_.mood, brief_.seed)) + " bpm";
            break;
        case Stage::Look: out.note = std::to_string(script_.scenes.size()) + " pictures, " + brief_.look.layout; break;
        case Stage::Finish: out.note = "spot.starproj and mix.wav"; break;
        case Stage::Airing: out.note = "in the schedule as " + asset_id(); break;
        default: break;
        }
    }
    return out;
}

bool Job::fail(Stage s, std::string why) {
    failed_[std::size_t(idx(s))] = std::move(why);
    return false;
}

void Job::set_script(Script s) {
    const bool was_done = info(Stage::Script).state == State::Done;
    script_ = std::move(s);
    if (was_done || done_[idx(Stage::Script)].empty()) done_[idx(Stage::Script)] = fp(Stage::Script);
}

bool Job::run(Stage s, const edit::ai::Harness* h, const edit::ai::Runner& runner) {
    StageInfo in = info(s);
    if (in.state == State::Blocked) return fail(s, in.note);
    if (s == Stage::Review || s == Stage::Airing) return false; // these have their own actions
    std::error_code ec;
    fs::create_directories(folder_, ec);
    if (ec) return fail(s, "can't make the folder " + folder_);
    failed_[std::size_t(idx(s))].clear();
    const Brief& b = brief_;

    switch (s) {
    case Stage::Material: return true;
    case Stage::Script:
        script_ = (b.writer == "model" && h) ? write_script(b, *h) : write_script(b);
        if (b.writer == "model" && !h) script_.notes.push_back("no model harness here, so the rules wrote it");
        break;
    case Stage::Voice: {
        voice_len_.assign(script_.scenes.size(), 0);
        voice_engine_.clear();
        if (b.voice.engine == "none") break;
        for (std::size_t i = 0; i < script_.scenes.size(); ++i) {
            std::string text = speakable(script_.scenes[i].narration);
            fs::remove(voice_path(int(i)), ec);
            if (count_words(text) == 0) continue;
            Spoken sp = speak(text, b.voice, runner);
            if (!sp.ok) {
                if (b.voice.engine == "auto" && i == 0) {
                    // nothing on this system can speak: the spot goes out
                    // without narration, and the note says so
                    voice_engine_.clear();
                    voice_len_.assign(script_.scenes.size(), 0);
                    done_[idx(s)] = fp(s);
                    failed_[idx(s)].clear();
                    save();
                    return true;
                }
                return fail(s, "scene " + std::to_string(i + 1) + ": " + sp.error);
            }
            std::string err;
            if (!save_wav(voice_path(int(i)), sp.audio, &err)) return fail(s, err);
            voice_len_[i] = sp.audio.seconds();
            voice_engine_ = sp.engine;
        }
        break;
    }
    case Stage::Music: {
        fs::remove(music_path(), ec);
        if (b.music.source == "none") break;
        Audio a;
        if (b.music.source == "file") {
            std::string err;
            auto in_a = load_wav(b.music.file, &err);
            if (!in_a) return fail(s, err);
            a = convert(*in_a);
            // to the spot's length, with a fade at the end
            const auto frames = std::size_t(b.seconds) * 48000;
            a.samples.resize(frames * 2, 0);
            const std::size_t fade = 48000 * 3 / 2;
            for (std::size_t i = frames > fade ? frames - fade : 0; i < frames; ++i) {
                double g = double(frames - i) / double(fade);
                a.samples[2 * i] = std::int16_t(a.samples[2 * i] * g);
                a.samples[2 * i + 1] = std::int16_t(a.samples[2 * i + 1] * g);
            }
        } else {
            a = compose(b.mood, b.seconds, b.seed);
        }
        std::string err;
        if (!save_wav(music_path(), a, &err)) return fail(s, err);
        break;
    }
    case Stage::Look:
        for (std::size_t i = 0; i < script_.scenes.size(); ++i) {
            std::string err;
            if (!draw_scene(scene_path(int(i)), script_.scenes[i], b, int(i), int(script_.scenes.size()), &err))
                return fail(s, "scene " + std::to_string(i + 1) + ": " + err);
        }
        break;
    case Stage::Finish: {
        const double total = b.seconds;
        std::vector<double> vl = voice_len_;
        vl.resize(script_.scenes.size(), 0);
        times_ = scene_times(script_, total, vl);
        std::vector<double> starts(times_.size(), 0);
        for (std::size_t i = 1; i < times_.size(); ++i) starts[i] = starts[i - 1] + times_[i - 1];
        double need = 0;
        for (double v : vl) need += v > 0 ? v + 0.5 : 0;
        if (need > total + 0.05)
            script_.notes.push_back("the narration runs " + num(need - total).substr(0, num(need - total).size() - 2) +
                                    " s long for the spot; shorten the script or raise the voice speed");

        auto [w, hgt] = frame_size(b.aspect);
        edit::Format f;
        f.width = w;
        f.height = hgt;
        edit::Project p = edit::Project::blank(f);
        p.title = b.name;
        edit::Editor ed(p);
        constexpr edit::Us S = edit::kSecond;
        auto us = [](double sec) { return edit::Us(std::llround(sec * double(edit::kSecond))); };
        for (std::size_t i = 0; i < script_.scenes.size(); ++i) {
            edit::Media m;
            m.path = scene_path(int(i));
            m.name = "Scene " + std::to_string(i + 1);
            m.kind = edit::MediaKind::Image;
            std::string id = ed.import(m);
            auto clip = ed.add_media(0, id, us(starts[i]), us(times_[i]));
            if (clip && b.look.dip && i > 0) ed.set_transition(clip, {edit::TransitionKind::Dip, S * 3 / 10, {}});
            ed.add_marker(us(starts[i]), script_.scenes[i].headline);
        }
        std::vector<Audio> voices(script_.scenes.size());
        std::vector<double> vstart(script_.scenes.size(), 0);
        for (std::size_t i = 0; i < script_.scenes.size(); ++i) {
            vstart[i] = starts[i] + 0.15;
            if (vl[i] <= 0) continue;
            auto a = load_wav(voice_path(int(i)));
            if (!a) return fail(s, "voice " + std::to_string(i + 1) + " is missing; run the voice again");
            voices[i] = std::move(*a);
            edit::Media m;
            m.path = voice_path(int(i));
            m.name = "Voice " + std::to_string(i + 1);
            m.kind = edit::MediaKind::Audio;
            m.length = us(vl[i]);
            std::string id = ed.import(m);
            ed.add_media(3, id, us(vstart[i]), 0);
        }
        Audio bed;
        if (b.music.source != "none") {
            auto a = load_wav(music_path());
            if (!a) return fail(s, "music.wav is missing; run the music again");
            bed = std::move(*a);
            edit::Media m;
            m.path = music_path();
            m.name = "Music";
            m.kind = edit::MediaKind::Audio;
            m.length = us(bed.seconds());
            std::string id = ed.import(m);
            auto clip = ed.add_media(4, id, 0, us(total));
            if (clip) {
                const double base = std::pow(10.0, b.music.level_db / 20);
                const double dip = base * std::pow(10.0, duck_db(b.music.duck) / 20);
                ed.set_key(clip, true, {0, base});
                for (std::size_t i = 0; i < voices.size(); ++i) {
                    if (vl[i] <= 0 || dip == base) continue;
                    ed.set_key(clip, true, {us(std::max(0.0, vstart[i] - 0.15)), base});
                    ed.set_key(clip, true, {us(vstart[i]), dip});
                    ed.set_key(clip, true, {us(vstart[i] + vl[i]), dip});
                    ed.set_key(clip, true, {us(std::min(total, vstart[i] + vl[i] + 0.4)), base});
                }
            }
        }
        ed.set_in_out(0, us(total));
        std::string err;
        if (!edit::save_project(ed.project(), project_path(), &err)) return fail(s, err);
        Audio m = mix(bed, voices, vstart, b.music.level_db, b.music.duck, total);
        if (!save_wav(mix_path(), m, &err)) return fail(s, err);
        break;
    }
    case Stage::Review:
    case Stage::Airing: return false;
    }
    done_[std::size_t(idx(s))] = fp(s);
    save();
    return true;
}

bool Job::run_all(const edit::ai::Harness* h, const edit::ai::Runner& runner) {
    for (Stage s : {Stage::Material, Stage::Script, Stage::Voice, Stage::Music, Stage::Look, Stage::Finish}) {
        if (info(s).state == State::Done) continue;
        if (!run(s, h, runner)) return false;
    }
    return true;
}

bool Job::approve(std::string by) {
    StageInfo in = info(Stage::Review);
    if (in.state == State::Blocked) return false;
    approved_by_ = std::move(by);
    changes_.clear();
    done_[idx(Stage::Review)] = fp(Stage::Review);
    save();
    return true;
}

void Job::ask_changes(std::string note) {
    changes_ = std::move(note);
    done_[idx(Stage::Review)].clear();
    approved_by_.clear();
    save();
}

sched::Asset Job::asset() const {
    sched::Asset a;
    a.id = asset_id();
    a.title = brief_.name;
    a.category = brief_.kind;
    a.folder = "spots";
    a.length = sched::Ms(brief_.seconds) * 1000;
    return a;
}

bool Job::air(sched::Schedule& sc, std::string* error) {
    if (info(Stage::Review).state != State::Done) {
        if (error) *error = "the spot isn't approved";
        return false;
    }
    if (!sc.library.add(asset())) {
        if (error) *error = "the spot's name can't go in the schedule";
        failed_[idx(Stage::Airing)] = "the spot's name can't go in the schedule";
        return false;
    }
    failed_[idx(Stage::Airing)].clear();
    done_[idx(Stage::Airing)] = fp(Stage::Airing);
    save();
    return true;
}

bool Job::air(const std::string& schedule_path, std::string* error) {
    auto fail_air = [&](std::string why) {
        if (error) *error = why;
        failed_[idx(Stage::Airing)] = why;
        return false;
    };
    if (info(Stage::Review).state != State::Done) {
        if (error) *error = "the spot isn't approved";
        return false;
    }
    sched::Schedule sc;
    std::error_code ec;
    if (fs::exists(schedule_path, ec)) {
        sched::LoadError le;
        auto loaded = sched::load_text(read_file(schedule_path), &le);
        if (!loaded) return fail_air("the schedule file has a bad line " + std::to_string(le.line) + ": " + le.reason);
        sc = std::move(*loaded);
    }
    if (!air(sc, error)) return false;
    if (!write_file(schedule_path, sched::save_text(sc))) return fail_air("can't write " + schedule_path);
    return true;
}

bool Job::save(std::string* error) const {
    std::error_code ec;
    fs::create_directories(folder_, ec);
    json::Value v = json::Value::object();
    v["version"] = 1;
    v["brief"] = to_json(brief_);
    v["script"] = to_json(script_);
    json::Value st = json::Value::object();
    for (int i = 0; i < kStageCount; ++i) {
        json::Value o = json::Value::object();
        o["done"] = done_[std::size_t(i)];
        o["failed"] = failed_[std::size_t(i)];
        st[to_string(Stage(i))] = std::move(o);
    }
    v["stages"] = std::move(st);
    json::Value vl = json::Value::array();
    for (double d : voice_len_) vl.push(d);
    v["voice_seconds"] = std::move(vl);
    v["voice_engine"] = voice_engine_;
    json::Value tm = json::Value::array();
    for (double d : times_) tm.push(d);
    v["times"] = std::move(tm);
    v["approved_by"] = approved_by_;
    v["changes"] = changes_;
    if (!write_file(folder_ + "/job.json", json::dump(v, 2) + "\n")) {
        if (error) *error = "can't write " + folder_ + "/job.json";
        return false;
    }
    return true;
}

std::optional<Job> Job::open(const std::string& folder, std::string* error) {
    std::string text = read_file(folder + "/job.json");
    json::ParseError pe;
    auto v = json::parse(text, &pe);
    if (!v) {
        if (error) *error = "can't read " + folder + "/job.json: " + pe.reason;
        return std::nullopt;
    }
    Job j(folder, brief_from_json((*v)["brief"]));
    j.script_ = script_from_json((*v)["script"]);
    for (int i = 0; i < kStageCount; ++i) {
        const auto& o = (*v)["stages"][to_string(Stage(i))];
        j.done_[std::size_t(i)] = o["done"].str();
        j.failed_[std::size_t(i)] = o["failed"].str();
    }
    for (const auto& d : (*v)["voice_seconds"].items()) j.voice_len_.push_back(d.as_number());
    j.voice_engine_ = (*v)["voice_engine"].str();
    for (const auto& d : (*v)["times"].items()) j.times_.push_back(d.as_number());
    j.approved_by_ = (*v)["approved_by"].str();
    j.changes_ = (*v)["changes"].str();
    return j;
}

} // namespace playplay::spot
