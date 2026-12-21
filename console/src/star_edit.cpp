// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "star_edit.hpp"

#include "playplay/edit/probe.hpp"
#include "playplay/core/tiers.hpp"

#include <linux/input-event-codes.h>

#include <algorithm>
#include <cstdlib>
#include <cerrno>
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>

extern char** environ;

namespace playplay::console::detail {

namespace json = playplay::json;
using ed::Us;

struct StarEdit::Job {
    mutable std::mutex m;
    bool running = false;
    std::string answer;
    bool scene_running = false;
    bool scene_done = false; ///< finished, not yet picked up by scene_poll()
    std::string scene_status;
};

namespace {

std::string lower_ext(const std::string& p) {
    const auto dot = p.find_last_of('.');
    const auto slash = p.find_last_of('/');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
        return {};
    std::string e = p.substr(dot + 1);
    for (char& c : e)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return e;
}

std::string default_key_file() {
    if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x)
        return std::string(x) + "/playplay/ai-keys";
    if (const char* h = std::getenv("HOME"); h && *h)
        return std::string(h) + "/.config/playplay/ai-keys";
    return {};
}

std::string default_project_dir() {
    if (const char* h = std::getenv("HOME"); h && *h)
        return std::string(h) + "/StarEdit";
    return "/tmp";
}

} // namespace

StarEdit::StarEdit(std::string project_path, std::string key_file)
    : job_(std::make_shared<Job>()), key_file_(key_file.empty() ? default_key_file() : std::move(key_file)) {
    refresh_harness();
    if (!project_path.empty()) {
        std::string why;
        if (auto p = ed::load_project(project_path, &why)) {
            editor.reset(std::move(*p));
            path = project_path;
            status = "Opened " + path;
        } else {
            struct stat st{};
            if (stat(project_path.c_str(), &st) == 0)
                status = "Could not open " + project_path + ": " + why;
            else
                status = "New project, saves to " + project_path;
            path = project_path;
        }
    }
}

void StarEdit::seek(Us t) {
    playhead = std::clamp<Us>(editor.project().format.to_frame(t), 0, std::max<Us>(editor.project().duration(), 0));
}

void StarEdit::play(double r) {
    rate = r;
    last_ns_ = 0;
}

void StarEdit::tick(std::int64_t now_ns) {
    if (rate == 0) {
        last_ns_ = 0;
        return;
    }
    if (last_ns_ == 0) {
        last_ns_ = now_ns;
        return;
    }
    const double step = double(now_ns - last_ns_) / 1000.0 * rate;
    last_ns_ = now_ns;
    const Us end = editor.project().duration();
    Us t = playhead + Us(step);
    if (t >= end || t <= 0) {
        t = std::clamp<Us>(t, 0, end);
        rate = 0;
    }
    playhead = t; // not snapped to frames while moving
}

const ed::Clip* StarEdit::shown(int* on_track) const {
    const auto& p = editor.project();
    // Graphics over the top video over the bottom one.
    for (int t = int(p.tracks.size()) - 1; t >= 0; --t) {
        if (ed::is_audio(p.tracks[std::size_t(t)].kind) || p.tracks[std::size_t(t)].mute)
            continue;
        if (const ed::Clip* c = p.clip_at(t, playhead)) {
            if (on_track)
                *on_track = t;
            return c;
        }
    }
    return nullptr;
}

void StarEdit::split() {
    std::uint64_t id = 0;
    if (const ed::Clip* c = editor.project().find(selected); c && playhead > c->start && playhead < c->end())
        id = selected;
    else if (const ed::Clip* c2 = editor.project().clip_at(track, playhead))
        id = c2->id;
    if (!id) {
        status = "Nothing to split under the playhead";
        return;
    }
    if (const std::uint64_t second = editor.split(id, playhead)) {
        selected = second;
        status = "Split at " + ed::timecode(playhead, editor.project().format);
    } else {
        status = "Can't split there";
    }
}

void StarEdit::razor() {
    const int n = editor.razor(playhead);
    status = n ? "Cut " + std::to_string(n) + (n == 1 ? " clip" : " clips") + " at " +
                     ed::timecode(playhead, editor.project().format)
               : "Nothing to cut under the playhead";
}

void StarEdit::remove(bool ripple) {
    if (!selected || !editor.remove(selected, ripple)) {
        status = "Pick a clip first";
        return;
    }
    selected = 0;
    status = ripple ? "Removed the clip and closed the gap" : "Removed the clip";
}

void StarEdit::trim_to_playhead(bool start) {
    const ed::Clip* c = editor.project().find(selected);
    if (!c) {
        status = "Pick a clip first";
        return;
    }
    const bool ok = start ? editor.trim_start(selected, playhead - c->start, true)
                          : editor.trim_end(selected, playhead - c->end(), true);
    status = ok ? (start ? "Trimmed the start to the playhead" : "Trimmed the end to the playhead")
                : "Can't trim there";
    if (ok && start) {
        if (const ed::Clip* now = editor.project().find(selected))
            seek(now->start);
    }
}

void StarEdit::nudge(int frames) {
    int t = 0;
    const ed::Clip* c = editor.project().find(selected, &t);
    if (!c) {
        status = "Pick a clip first";
        return;
    }
    const Us at = std::max<Us>(0, c->start + frames * frame());
    status = editor.move(selected, t, at) ? "Moved " + std::to_string(frames) + (std::abs(frames) == 1 ? " frame" : " frames")
                                           : "Something is in the way";
}

void StarEdit::move_clip(std::uint64_t id, int to_track, Us at) {
    at = std::max<Us>(0, editor.project().format.to_frame(at));
    if (snap)
        at = editor.snap(at, 8 * per_px, id, playhead);
    status = editor.move(id, to_track, at) ? "Moved to " + ed::timecode(at, editor.project().format)
                                            : "Something is in the way";
}

void StarEdit::toggle_marker() {
    if (editor.remove_marker(playhead)) {
        status = "Marker removed";
        return;
    }
    editor.add_marker(editor.project().format.to_frame(playhead));
    status = "Marker at " + ed::timecode(playhead, editor.project().format);
}

void StarEdit::mark_in() {
    const auto& p = editor.project();
    editor.set_in_out(p.format.to_frame(playhead), p.out >= 0 && p.out > playhead ? p.out : -1);
    status = "In at " + ed::timecode(playhead, p.format);
}

void StarEdit::mark_out() {
    const auto& p = editor.project();
    editor.set_in_out(p.in >= 0 && p.in < playhead ? p.in : -1, p.format.to_frame(playhead));
    status = "Out at " + ed::timecode(playhead, p.format);
}

void StarEdit::add_card(bool lower_third, const std::string& text) {
    ed::Card c;
    c.style = lower_third ? "lower-third" : "title";
    c.text = text.empty() ? (lower_third ? "Name" : "Title") : text;
    if (lower_third)
        c.sub = "Title";
    int cg = 2;
    for (std::size_t i = 0; i < editor.project().tracks.size(); ++i)
        if (editor.project().tracks[i].kind == ed::TrackKind::Overlay) {
            cg = int(i);
            break;
        }
    const Us len = 5 * ed::kSecond;
    if (const std::uint64_t id = editor.add_card(cg, c, editor.project().format.to_frame(playhead), len)) {
        selected = id;
        status = lower_third ? "Lower third added" : "Title added";
    } else {
        status = "Something is already on the graphics track there";
    }
}

void StarEdit::add_picked_media() {
    const auto& p = editor.project();
    if (picked_media >= p.media.size()) {
        status = "Add some media first: type its path and press Add";
        return;
    }
    const ed::Media& m = p.media[picked_media];
    int t = track;
    const bool audio = m.kind == ed::MediaKind::Audio;
    if (t < 0 || t >= int(p.tracks.size()) || audio != ed::is_audio(p.tracks[std::size_t(t)].kind) ||
        p.tracks[std::size_t(t)].kind == ed::TrackKind::Overlay) {
        t = -1;
        for (std::size_t i = 0; i < p.tracks.size(); ++i)
            if (audio ? p.tracks[i].kind == ed::TrackKind::Music : p.tracks[i].kind == ed::TrackKind::Video) {
                t = int(i);
                break;
            }
    }
    if (t < 0) {
        status = "No track takes that kind of media";
        return;
    }
    const std::string id = m.id, name = m.name;
    if (const std::uint64_t c = editor.add_media(t, id, p.format.to_frame(playhead), 0, ed::Place::Insert)) {
        selected = c;
        if (const ed::Clip* added = editor.project().find(c))
            playhead = added->end(); // ready for the next clip
        status = "Added " + name;
    } else {
        status = "Can't put " + name + " there";
    }
}

void StarEdit::undo() { status = editor.undo() ? "Undone" : "Nothing to undo"; }
void StarEdit::redo() { status = editor.redo() ? "Redone" : "Nothing to redo"; }

void StarEdit::set_transition(ed::TransitionKind k) {
    if (!selected) {
        status = "Pick a clip first";
        return;
    }
    ed::Transition tr;
    tr.kind = k;
    tr.length = k == ed::TransitionKind::Cut ? 0 : editor.project().format.to_frame(ed::kSecond / 2);
    status = editor.set_transition(selected, tr) ? std::string("Transition: ") + ed::to_string(k)
                                                  : "Can't set that transition";
}

void StarEdit::toggle_fade(bool in) {
    const ed::Clip* c = editor.project().find(selected);
    if (!c) {
        status = "Pick a clip first";
        return;
    }
    const Us half = editor.project().format.to_frame(ed::kSecond / 2);
    Us fi = c->fade_in, fo = c->fade_out;
    (in ? fi : fo) = (in ? fi : fo) ? 0 : half;
    status = editor.set_fades(selected, fi, fo) ? (in ? "Fade in " : "Fade out ") + std::string((in ? fi : fo) ? "on" : "off")
                                                : "Can't fade that clip";
}

void StarEdit::change_speed(bool faster) {
    const ed::Clip* c = editor.project().find(selected);
    if (!c) {
        status = "Pick a clip first";
        return;
    }
    static const double steps[] = {0.25, 0.5, 0.75, 1, 1.25, 1.5, 2, 4};
    double next = c->speed;
    if (faster) {
        for (double s : steps)
            if (s > c->speed + 1e-9) {
                next = s;
                break;
            }
    } else {
        for (auto it = std::rbegin(steps); it != std::rend(steps); ++it)
            if (*it < c->speed - 1e-9) {
                next = *it;
                break;
            }
    }
    char b[48];
    std::snprintf(b, sizeof b, "Speed %g%%", next * 100);
    status = editor.set_speed(selected, next) ? b : "Something is in the way at that speed";
}

void StarEdit::toggle_mute(int t) {
    const auto& p = editor.project();
    if (t < 0 || t >= int(p.tracks.size()))
        return;
    const auto& tr = p.tracks[std::size_t(t)];
    editor.set_track(t, !tr.mute, tr.locked);
}

void StarEdit::toggle_lock(int t) {
    const auto& p = editor.project();
    if (t < 0 || t >= int(p.tracks.size()))
        return;
    const auto& tr = p.tracks[std::size_t(t)];
    editor.set_track(t, tr.mute, !tr.locked);
}

void StarEdit::open_path(const std::string& raw) {
    std::string p = raw;
    while (!p.empty() && p.back() == ' ')
        p.pop_back();
    while (!p.empty() && p.front() == ' ')
        p.erase(p.begin());
    if (p.empty()) {
        status = "Type a path first";
        return;
    }
    const std::string ext = lower_ext(p);
    if (ext == "starproj" || ext == "json") {
        std::string why;
        if (auto proj = ed::load_project(p, &why)) {
            editor.reset(std::move(*proj));
            path = p;
            selected = 0;
            playhead = 0;
            fitted = false;
            status = "Opened " + p;
        } else {
            status = "Could not open " + p + ": " + why;
        }
        return;
    }
    struct stat st{};
    if (stat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        status = "No file at " + p;
        return;
    }
    ed::Media m;
    m.path = p;
    static const char* audio[] = {"wav", "mp3", "aac", "m4a", "flac", "ogg", "opus"};
    static const char* image[] = {"png", "jpg", "jpeg", "bmp", "gif", "webp", "tga"};
    m.kind = ed::MediaKind::Video;
    for (const char* a : audio)
        if (ext == a)
            m.kind = ed::MediaKind::Audio;
    for (const char* i : image)
        if (ext == i)
            m.kind = ed::MediaKind::Image;
    // The length from the file's own headers; when they can't tell, sound
    // and video come in at ten seconds and can be trimmed.
    m.length = 0;
    if (m.kind != ed::MediaKind::Image) {
        const ed::Probe pr = ed::probe_media(p);
        m.length = pr.length_ms > 0 ? pr.length_ms * 1000 : 10 * ed::kSecond;
    }
    const std::string id = editor.import(std::move(m));
    const ed::Media* added = editor.project().find_media(id);
    const std::string name = added ? added->name : p;
    picked_media = editor.project().media.size() - 1;
    status = "Added " + name + " to the media list";
}

bool StarEdit::save(const std::string& to) {
    std::string target = to;
    if (target.empty())
        target = path;
    if (target.empty()) {
        std::string name;
        for (char c : editor.project().title)
            name.push_back(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' ? c : '_');
        if (name.empty())
            name = "Untitled";
        const std::string dir = default_project_dir();
        mkdir(dir.c_str(), 0755);
        target = dir + "/" + name + ".starproj";
    }
    std::string why;
    if (!ed::save_project(editor.project(), target, &why)) {
        status = "Not saved: " + why;
        return false;
    }
    path = target;
    editor.saved();
    status = "Saved " + target;
    return true;
}

void StarEdit::fit(std::uint32_t width_px) {
    const Us d = std::max<Us>(editor.project().duration(), 30 * ed::kSecond);
    per_px = std::max<Us>(1000, d / std::max<std::uint32_t>(width_px, 50) + 1);
    view_start = 0;
    fitted = true;
}

void StarEdit::zoom(bool in) {
    const Us old = per_px;
    per_px = std::clamp<Us>(in ? per_px / 2 : per_px * 2, 500, 20 * ed::kSecond);
    // Keep the playhead where it was on screen.
    view_start = std::max<Us>(0, playhead - (playhead - view_start) / old * per_px);
}

bool StarEdit::key(int code, bool shift, bool ctrl) {
    if (ctrl) {
        switch (code) {
        case KEY_Z: shift ? redo() : undo(); return true;
        case KEY_Y: redo(); return true;
        case KEY_S: save(); return true;
        default: return false;
        }
    }
    const Us f = frame();
    switch (code) {
    case KEY_SPACE: play(rate == 0 ? 1 : 0); return true;
    case KEY_K: play(0); return true;
    case KEY_L: play(rate <= 0 ? 1 : std::min(rate * 2, 8.0)); return true;
    case KEY_J: play(rate >= 0 ? -1 : std::max(rate * 2, -8.0)); return true;
    case KEY_LEFT: play(0); seek(playhead - (shift ? ed::kSecond : f)); return true;
    case KEY_RIGHT: play(0); seek(playhead + (shift ? ed::kSecond : f)); return true;
    case KEY_HOME: play(0); seek(0); return true;
    case KEY_END: play(0); seek(editor.project().duration()); return true;
    case KEY_UP:
    case KEY_DOWN: {
        // To the previous or next cut on any track.
        play(0);
        Us best = code == KEY_UP ? 0 : editor.project().duration();
        for (const auto& t : editor.project().tracks)
            for (const auto& c : t.clips)
                for (Us e : {c.start, c.end()}) {
                    if (code == KEY_UP && e < playhead && e > best)
                        best = e;
                    if (code == KEY_DOWN && e > playhead && e < best)
                        best = e;
                }
        seek(best);
        return true;
    }
    case KEY_S: split(); return true;
    case KEY_C: razor(); return true;
    case KEY_M: toggle_marker(); return true;
    case KEY_N:
        snap = !snap;
        status = snap ? "Snapping on" : "Snapping off";
        return true;
    case KEY_I: mark_in(); return true;
    case KEY_O: mark_out(); return true;
    case KEY_Q: trim_to_playhead(true); return true;
    case KEY_W: trim_to_playhead(false); return true;
    case KEY_DELETE: remove(shift); return true;
    case KEY_BACKSPACE: remove(true); return true;
    case KEY_COMMA: nudge(shift ? -10 : -1); return true;
    case KEY_DOT: nudge(shift ? 10 : 1); return true;
    case KEY_T: add_card(shift, {}); return true;
    case KEY_EQUAL: zoom(true); return true;
    case KEY_MINUS: zoom(false); return true;
    case KEY_ENTER: case KEY_KPENTER: add_picked_media(); return true;
    default: return false;
    }
}

void StarEdit::ask(const std::string& question) {
    if (question.empty()) {
        status = "Type a question for the model first";
        return;
    }
    {
        std::lock_guard<std::mutex> l(job_->m);
        if (job_->running) {
            status = "Still waiting on the last answer";
            return;
        }
        job_->running = true;
        job_->answer.clear();
    }
    std::string proj = json::dump(ed::to_json(editor.project()), 0);
    if (proj.size() > 60'000)
        proj.resize(60'000);
    ed::ai::Request r;
    r.route = "sonnet";
    r.system =
        "You help an editor cut news and promo videos in PlayPlay Star Edit, a non-linear editor with the tracks "
        "V1, V2, CG (graphics), Voice, Music and FX. Times in the project are in microseconds. Answer briefly and "
        "practically. Here is the project as it stands:\n" +
        proj + "\nThe playhead is at " + ed::timecode(playhead, editor.project().format) + ".";
    r.messages = {{"user", question}};
    r.max_tokens = 2048;
    status = "Asking the model";
    refresh_harness();
    auto job = job_;
    ed::ai::Harness h(ed::ai::Settings::from_env(key_file_));
    // Detached: an answer that comes after the window is closed is dropped.
    std::thread([job, h = std::move(h), r = std::move(r)]() {
        playplay::core::set_thread_tier(playplay::core::Tier::Work);
        ed::ai::Result res = h.complete(r);
        std::lock_guard<std::mutex> l(job->m);
        job->answer = res.ok ? res.text : "No answer: " + res.error;
        job->running = false;
    }).detach();
}

bool StarEdit::asking() const {
    std::lock_guard<std::mutex> l(job_->m);
    return job_->running;
}

std::string StarEdit::answer() const {
    std::lock_guard<std::mutex> l(job_->m);
    return job_->answer;
}

void StarEdit::refresh_harness() {
    const ed::ai::Harness h(ed::ai::Settings::from_env(key_file_));
    std::string out;
    for (const auto& [step, ready] : h.readiness("sonnet")) {
        if (!ready)
            continue;
        if (!out.empty())
            out += ", ";
        out += step.provider == ed::ai::Provider::Local ? "a local model if one is running"
                                                         : ed::ai::to_string(step.provider);
    }
    ready_ = "Models: " + out;
}

// ---- PlayPlay Studio scene clips ----

namespace {

/// Runs argv quietly (no shell); true when it exits 0.
bool run_quiet(const std::vector<std::string>& argv) {
    std::vector<char*> a;
    for (const std::string& x : argv)
        a.push_back(const_cast<char*>(x.c_str()));
    a.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    pid_t pid = 0;
    const int rc = posix_spawnp(&pid, a[0], &fa, nullptr, a.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0)
        return false;
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

} // namespace

std::optional<ed::SceneLink> StarEdit::picked_scene() const {
    if (const ed::Clip* c = editor.project().find(selected))
        return ed::scene_link(*c);
    return std::nullopt;
}

bool StarEdit::scene_busy() const {
    std::lock_guard<std::mutex> l(job_->m);
    return job_->scene_running;
}

void StarEdit::scene_change(const std::vector<std::string>& change) {
    const auto link = picked_scene();
    if (!link) {
        status = "Pick a clip that PlayPlay Studio rendered";
        return;
    }
    {
        std::lock_guard<std::mutex> l(job_->m);
        if (job_->scene_running) {
            status = "Still re-rendering the last change";
            return;
        }
    }
    if (!save()) // the re-render rewrites the project file, so our edits go in first
        return;
    {
        std::lock_guard<std::mutex> l(job_->m);
        job_->scene_running = true;
        job_->scene_done = false;
    }
    std::string what;
    for (const std::string& w : change)
        what += (what.empty() ? "" : " ") + w;
    status = "Re-rendering " + link->name + " (" + what + ")...";
    auto cmds = ed::scene_commands(*link, path, change);
    std::thread([job = job_, cmds = std::move(cmds), name = link->name, what]() {
        bool ok = true;
        for (const auto& c : cmds)
            if (!(ok = run_quiet(c)))
                break;
        std::lock_guard<std::mutex> l(job->m);
        job->scene_running = false;
        job->scene_done = true;
        job->scene_status = ok ? "Re-rendered " + name + " (" + what + ")"
                               : "Couldn't change " + name + ": is the animation engine installed?";
    }).detach();
}

void StarEdit::scene_poll() {
    std::string done;
    {
        std::lock_guard<std::mutex> l(job_->m);
        if (!job_->scene_done)
            return;
        job_->scene_done = false;
        done = job_->scene_status;
    }
    std::string why;
    if (auto proj = ed::load_project(path, &why)) {
        const ed::Us at = playhead;
        const std::uint64_t pick = selected;
        editor.reset(std::move(*proj));
        playhead = at;
        selected = pick;
        status = done;
    } else {
        status = done + "; couldn't open the project again: " + why;
    }
}

} // namespace playplay::console::detail
