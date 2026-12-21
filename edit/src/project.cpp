// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/edit/project.hpp"
#include "playplay/edit/srt.hpp"

#include "playplay/edit/zip.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace playplay::edit {

// --- format ------------------------------------------------------------------------

Us Format::frame() const noexcept {
    if (fps_num <= 0 || fps_den <= 0) return kSecond / 30;
    return Us(std::int64_t(fps_den) * kSecond / fps_num);
}
std::int64_t Format::frame_number(Us t) const noexcept {
    if (fps_num <= 0 || fps_den <= 0) return t / (kSecond / 30);
    long double f = static_cast<long double>(t) * fps_num / (static_cast<long double>(fps_den) * kSecond);
    return std::int64_t(std::floor(f + 1e-9L));
}
Us Format::frame_time(std::int64_t n) const noexcept {
    if (fps_num <= 0 || fps_den <= 0) return n * (kSecond / 30);
    long double t = static_cast<long double>(n) * fps_den * kSecond / fps_num;
    return Us(std::ceil(t - 1e-9L));
}
Us Format::to_frame(Us t) const noexcept { return frame_time(frame_number(t)); }

std::optional<Format> format_preset(std::string_view name) {
    Format f;
    if (name == "1080p29.97") return f;
    if (name == "1080p30") {
        f.fps_num = 30;
        f.fps_den = 1;
        return f;
    }
    if (name == "720p29.97") {
        f.width = 1280;
        f.height = 720;
        return f;
    }
    if (name == "vertical") {
        f.width = 1080;
        f.height = 1920;
        f.fps_num = 30;
        f.fps_den = 1;
        return f;
    }
    if (name == "square") {
        f.width = 1080;
        f.height = 1080;
        f.fps_num = 30;
        f.fps_den = 1;
        return f;
    }
    if (name == "4:3") {
        f.width = 1440;
        f.height = 1080;
        return f;
    }
    return std::nullopt;
}

const char* to_string(MediaKind k) noexcept {
    switch (k) {
    case MediaKind::Video: return "video";
    case MediaKind::Audio: return "audio";
    case MediaKind::Image: return "image";
    }
    return "video";
}
const char* to_string(TrackKind k) noexcept {
    switch (k) {
    case TrackKind::Video: return "video";
    case TrackKind::Overlay: return "overlay";
    case TrackKind::Voice: return "voice";
    case TrackKind::Music: return "music";
    case TrackKind::Effects: return "effects";
    }
    return "video";
}
bool is_audio(TrackKind k) noexcept { return k == TrackKind::Voice || k == TrackKind::Music || k == TrackKind::Effects; }
const char* to_string(TransitionKind k) noexcept {
    switch (k) {
    case TransitionKind::Cut: return "cut";
    case TransitionKind::Dissolve: return "dissolve";
    case TransitionKind::Dip: return "dip";
    case TransitionKind::Wipe: return "wipe";
    case TransitionKind::Stinger: return "stinger";
    }
    return "cut";
}

double value_at(const std::vector<Key>& keys, Us t, double def) noexcept {
    if (keys.empty()) return def;
    if (t <= keys.front().at) return keys.front().value;
    if (t >= keys.back().at) return keys.back().value;
    for (std::size_t k = 1; k < keys.size(); ++k) {
        const Key& a = keys[k - 1];
        const Key& b = keys[k];
        if (t <= b.at) {
            if (b.at == a.at) return b.value;
            double f = double(t - a.at) / double(b.at - a.at);
            return a.value + (b.value - a.value) * f;
        }
    }
    return keys.back().value;
}

// --- clips and projects ----------------------------------------------------------------

Us Clip::out() const noexcept { return in + Us(std::llround(double(length) * speed)); }
Us Clip::source_at(Us t) const noexcept { return in + Us(std::llround(double(t - start) * speed)); }

Project Project::blank(const Format& f) {
    Project p;
    p.format = f;
    p.tracks = {{"V1", TrackKind::Video, false, false, {}},     {"V2", TrackKind::Video, false, false, {}},
                {"CG", TrackKind::Overlay, false, false, {}},   {"Voice", TrackKind::Voice, false, false, {}},
                {"Music", TrackKind::Music, false, false, {}}, {"FX", TrackKind::Effects, false, false, {}}};
    return p;
}

Us Project::duration() const noexcept {
    Us d = 0;
    for (const auto& t : tracks)
        if (!t.clips.empty()) d = std::max(d, t.clips.back().end());
    return d;
}

const Media* Project::find_media(std::string_view id) const noexcept {
    for (const auto& m : media)
        if (m.id == id) return &m;
    return nullptr;
}

const Clip* Project::find(std::uint64_t id, int* track) const noexcept {
    for (std::size_t t = 0; t < tracks.size(); ++t)
        for (const auto& c : tracks[t].clips)
            if (c.id == id) {
                if (track) *track = int(t);
                return &c;
            }
    return nullptr;
}
Clip* Project::find(std::uint64_t id, int* track) noexcept {
    return const_cast<Clip*>(static_cast<const Project*>(this)->find(id, track));
}

const Clip* Project::clip_at(int track, Us t) const noexcept {
    if (track < 0 || std::size_t(track) >= tracks.size()) return nullptr;
    for (const auto& c : tracks[std::size_t(track)].clips)
        if (t >= c.start && t < c.end()) return &c;
    return nullptr;
}

std::string Project::add_media(Media m) {
    if (m.id.empty() || find_media(m.id)) {
        for (std::uint64_t n = media.size() + 1;; ++n) {
            std::string id = "m" + std::to_string(n);
            if (!find_media(id)) {
                m.id = id;
                break;
            }
        }
    }
    if (m.name.empty()) {
        auto slash = m.path.find_last_of('/');
        m.name = slash == std::string::npos ? m.path : m.path.substr(slash + 1);
    }
    media.push_back(std::move(m));
    return media.back().id;
}

// --- edit helpers ------------------------------------------------------------------

namespace {

void sort_clips(Track& t) {
    std::sort(t.clips.begin(), t.clips.end(), [](const Clip& a, const Clip& b) { return a.start < b.start; });
}

/// Keys of `c` between `from` and `to` (clip-relative), moved to start at 0,
/// with the values at both ends added when anything is cut off.
std::vector<Key> cut_keys(const std::vector<Key>& keys, Us from, Us to) {
    if (keys.empty()) return {};
    std::vector<Key> out;
    out.push_back({0, value_at(keys, from)});
    for (const auto& k : keys)
        if (k.at > from && k.at < to) out.push_back({k.at - from, k.value});
    out.push_back({to - from, value_at(keys, to)});
    // drop flat repeats
    std::vector<Key> slim;
    for (std::size_t i = 0; i < out.size(); ++i) {
        bool inner = i > 0 && i + 1 < out.size();
        if (inner && out[i].value == out[i - 1].value && out[i].value == out[i + 1].value) continue;
        slim.push_back(out[i]);
    }
    return slim;
}

/// The part of `c` from timeline time `a` to `b` (inside the clip).
Clip part(const Clip& c, Us a, Us b) {
    Clip p = c;
    p.start = a;
    p.in = c.card ? c.in : c.source_at(a);
    p.length = b - a;
    p.opacity = cut_keys(c.opacity, a - c.start, b - c.start);
    p.volume = cut_keys(c.volume, a - c.start, b - c.start);
    if (a > c.start) {
        p.fade_in = 0;
        p.transition = {};
    }
    if (b < c.end()) p.fade_out = 0;
    p.fade_in = std::min(p.fade_in, p.length);
    p.fade_out = std::min(p.fade_out, p.length);
    return p;
}

/// Clears [a, b) on a track: clips inside go, clips across the edges are cut.
void clear_range(Project& p, Track& t, Us a, Us b) {
    if (b <= a) return;
    std::vector<Clip> keep;
    for (const auto& c : t.clips) {
        if (c.end() <= a || c.start >= b) {
            keep.push_back(c);
            continue;
        }
        if (c.start < a) keep.push_back(part(c, c.start, a));
        if (c.end() > b) {
            Clip r = part(c, b, c.end());
            if (c.start < a) r.id = p.next_id++; // the clip was split in two
            keep.push_back(std::move(r));
        }
    }
    t.clips = std::move(keep);
}

/// Moves every clip starting at or after `at` by `by`; a clip across `at`
/// is split there first.
void shift_from(Project& p, Track& t, Us at, Us by) {
    std::vector<Clip> next;
    for (const auto& c : t.clips) {
        if (c.start < at && c.end() > at) {
            next.push_back(part(c, c.start, at));
            Clip r = part(c, at, c.end());
            r.id = p.next_id++;
            r.start += by;
            next.push_back(std::move(r));
        } else if (c.start >= at) {
            Clip m = c;
            m.start += by;
            next.push_back(std::move(m));
        } else {
            next.push_back(c);
        }
    }
    t.clips = std::move(next);
    sort_clips(t);
}

/// Moves the clips after clip index `i` by `by`.
void shift_after(Track& t, std::size_t i, Us by) {
    for (std::size_t k = i + 1; k < t.clips.size(); ++k) t.clips[k].start += by;
}

/// Whether the clip's source range fits its media.
bool fits_media(const Project& p, const Clip& c) {
    if (c.length <= 0) return false;
    if (c.card || c.media.empty()) return true;
    const Media* m = p.find_media(c.media);
    if (!m) return false;
    if (m->kind == MediaKind::Image || m->length <= 0) return true;
    return c.in >= 0 && c.out() <= m->length;
}

bool track_takes(const Project& p, const Track& t, const Clip& c) {
    if (c.card) return !is_audio(t.kind);
    const Media* m = p.find_media(c.media);
    if (!m) return false;
    if (m->kind == MediaKind::Audio) return is_audio(t.kind);
    if (m->kind == MediaKind::Image) return !is_audio(t.kind);
    return true; // video carries both; its sound plays from a video track
}

std::size_t index_of(const Track& t, std::uint64_t id) {
    for (std::size_t i = 0; i < t.clips.size(); ++i)
        if (t.clips[i].id == id) return i;
    return t.clips.size();
}

bool place(Project& q, int track, Clip c, Place how) {
    Track& t = q.tracks[std::size_t(track)];
    if (c.start < 0 || !fits_media(q, c) || !track_takes(q, t, c)) return false;
    if (how == Place::Overwrite) clear_range(q, t, c.start, c.end());
    else shift_from(q, t, c.start, c.length);
    t.clips.push_back(std::move(c));
    sort_clips(t);
    return true;
}

} // namespace

// --- the editor --------------------------------------------------------------------

Editor::Editor(Project p) : p_(std::move(p)) {}

void Editor::reset(Project p) {
    p_ = std::move(p);
    undo_.clear();
    redo_.clear();
    dirty_ = false;
}

bool Editor::commit(Project q) {
    undo_.push_back(std::move(p_));
    if (undo_.size() > 1000) undo_.erase(undo_.begin());
    p_ = std::move(q);
    redo_.clear();
    dirty_ = true;
    return true;
}

std::string Editor::import(Media m) {
    Project q = p_;
    std::string id = q.add_media(std::move(m));
    commit(std::move(q));
    return id;
}

bool Editor::undo() {
    if (undo_.empty()) return false;
    redo_.push_back(std::move(p_));
    p_ = std::move(undo_.back());
    undo_.pop_back();
    dirty_ = true;
    return true;
}

bool Editor::redo() {
    if (redo_.empty()) return false;
    undo_.push_back(std::move(p_));
    p_ = std::move(redo_.back());
    redo_.pop_back();
    dirty_ = true;
    return true;
}

bool Editor::writable(int track) const noexcept {
    return track >= 0 && std::size_t(track) < p_.tracks.size() && !p_.tracks[std::size_t(track)].locked;
}

std::uint64_t Editor::add(int track, Clip c, Place how) {
    if (!writable(track)) return 0;
    Project q = p_;
    c.id = q.next_id++;
    std::uint64_t id = c.id;
    if (!place(q, track, std::move(c), how)) return 0;
    commit(std::move(q));
    return id;
}

std::uint64_t Editor::add_media(int track, const std::string& media_id, Us at, Us length, Place how) {
    const Media* m = p_.find_media(media_id);
    if (!m) return 0;
    Clip c;
    c.media = media_id;
    c.start = at;
    c.label = m->name;
    if (length <= 0) length = m->kind == MediaKind::Image || m->length <= 0 ? 5 * kSecond : m->length;
    c.length = length;
    return add(track, std::move(c), how);
}

std::uint64_t Editor::add_card(int track, Card card, Us at, Us length, Place how) {
    Clip c;
    c.start = at;
    c.length = length;
    c.label = card.text.empty() ? card.style : card.text;
    c.card = std::move(card);
    return add(track, std::move(c), how);
}

int Editor::add_captions(const std::vector<Cue>& cues, Us offset) {
    Project q = p_;
    int track = -1;
    for (std::size_t i = 0; i < q.tracks.size(); ++i)
        if (q.tracks[i].kind == TrackKind::Overlay && q.tracks[i].name == "Captions") track = int(i);
    if (track < 0) {
        q.tracks.push_back({"Captions", TrackKind::Overlay, false, false, {}});
        track = int(q.tracks.size()) - 1;
    } else if (q.tracks[std::size_t(track)].locked) {
        return 0;
    }
    int n = 0;
    for (const Cue& cue : cues) {
        const Us a = q.format.to_frame(cue.start + offset);
        const Us b = q.format.to_frame(cue.end + offset);
        if (a < 0 || b <= a || cue.text.empty()) continue;
        Clip c;
        c.id = q.next_id++;
        c.start = a;
        c.length = b - a;
        c.label = cue.text;
        c.card = Card{"caption", cue.text, {}, 0};
        if (place(q, track, std::move(c), Place::Overwrite)) ++n;
    }
    if (n == 0) return 0;
    commit(std::move(q));
    return n;
}

bool Editor::move(std::uint64_t id, int track, Us at, Place how) {
    int from = -1;
    const Clip* c = p_.find(id, &from);
    if (!c || !writable(from) || !writable(track)) return false;
    Project q = p_;
    Track& src = q.tracks[std::size_t(from)];
    std::size_t i = index_of(src, id);
    Clip moved = src.clips[i];
    src.clips.erase(src.clips.begin() + std::ptrdiff_t(i));
    moved.start = std::max<Us>(0, at);
    if (!place(q, track, std::move(moved), how)) return false;
    return commit(std::move(q));
}

bool Editor::trim_start(std::uint64_t id, Us delta, bool ripple) {
    int ti = -1;
    if (!p_.find(id, &ti) || !writable(ti) || delta == 0) return false;
    Project q = p_;
    Track& t = q.tracks[std::size_t(ti)];
    std::size_t i = index_of(t, id);
    Clip& c = t.clips[i];
    Clip n = c;
    if (!n.card) n.in += Us(std::llround(double(delta) * n.speed));
    n.length -= delta;
    if (n.length < q.format.frame()) return false;
    if (!fits_media(q, n)) return false;
    if (ripple) {
        // the clip stays where it is; everything after it closes up or opens
        c = n;
        shift_after(t, i, -delta);
    } else {
        n.start += delta;
        Us floor = i > 0 ? t.clips[i - 1].end() : 0;
        if (n.start < floor) return false;
        c = n;
    }
    c.fade_in = std::min(c.fade_in, c.length);
    return commit(std::move(q));
}

bool Editor::trim_end(std::uint64_t id, Us delta, bool ripple) {
    int ti = -1;
    if (!p_.find(id, &ti) || !writable(ti) || delta == 0) return false;
    Project q = p_;
    Track& t = q.tracks[std::size_t(ti)];
    std::size_t i = index_of(t, id);
    Clip n = t.clips[i];
    n.length += delta;
    if (n.length < q.format.frame() || !fits_media(q, n)) return false;
    if (!ripple && i + 1 < t.clips.size() && n.end() > t.clips[i + 1].start) return false;
    n.fade_out = std::min(n.fade_out, n.length);
    t.clips[i] = n;
    if (ripple) shift_after(t, i, delta);
    return commit(std::move(q));
}

bool Editor::roll(std::uint64_t id, Us delta) {
    int ti = -1;
    if (!p_.find(id, &ti) || !writable(ti) || delta == 0) return false;
    Project q = p_;
    Track& t = q.tracks[std::size_t(ti)];
    std::size_t i = index_of(t, id);
    if (i + 1 >= t.clips.size() || t.clips[i + 1].start != t.clips[i].end()) return false;
    Clip a = t.clips[i];
    Clip b = t.clips[i + 1];
    a.length += delta;
    b.start += delta;
    if (!b.card) b.in += Us(std::llround(double(delta) * b.speed));
    b.length -= delta;
    Us f = q.format.frame();
    if (a.length < f || b.length < f || !fits_media(q, a) || !fits_media(q, b)) return false;
    t.clips[i] = a;
    t.clips[i + 1] = b;
    return commit(std::move(q));
}

bool Editor::slip(std::uint64_t id, Us delta) {
    int ti = -1;
    const Clip* c = p_.find(id, &ti);
    if (!c || !writable(ti) || c->card || delta == 0) return false;
    const Media* m = p_.find_media(c->media);
    if (!m || m->kind == MediaKind::Image) return false;
    Project q = p_;
    Clip* n = q.find(id);
    n->in += delta;
    if (!fits_media(q, *n)) return false;
    return commit(std::move(q));
}

std::uint64_t Editor::split(std::uint64_t id, Us at) {
    int ti = -1;
    const Clip* c = p_.find(id, &ti);
    if (!c || !writable(ti) || at <= c->start || at >= c->end()) return 0;
    Project q = p_;
    Track& t = q.tracks[std::size_t(ti)];
    std::size_t i = index_of(t, id);
    Clip whole = t.clips[i];
    Clip right = part(whole, at, whole.end());
    right.id = q.next_id++;
    std::uint64_t rid = right.id;
    t.clips[i] = part(whole, whole.start, at);
    t.clips.insert(t.clips.begin() + std::ptrdiff_t(i + 1), std::move(right));
    commit(std::move(q));
    return rid;
}

int Editor::razor(Us at) {
    Project q = p_;
    int cuts = 0;
    for (std::size_t ti = 0; ti < q.tracks.size(); ++ti) {
        Track& t = q.tracks[ti];
        if (t.locked) continue;
        for (std::size_t i = 0; i < t.clips.size(); ++i) {
            Clip whole = t.clips[i];
            if (at <= whole.start || at >= whole.end()) continue;
            Clip right = part(whole, at, whole.end());
            right.id = q.next_id++;
            t.clips[i] = part(whole, whole.start, at);
            t.clips.insert(t.clips.begin() + std::ptrdiff_t(i + 1), std::move(right));
            ++cuts;
            break;
        }
    }
    if (cuts) commit(std::move(q));
    return cuts;
}

bool Editor::remove(std::uint64_t id, bool ripple) {
    int ti = -1;
    if (!p_.find(id, &ti) || !writable(ti)) return false;
    Project q = p_;
    Track& t = q.tracks[std::size_t(ti)];
    std::size_t i = index_of(t, id);
    Us len = t.clips[i].length;
    if (ripple) shift_after(t, i, -len);
    t.clips.erase(t.clips.begin() + std::ptrdiff_t(i));
    return commit(std::move(q));
}

bool Editor::set_speed(std::uint64_t id, double speed) {
    int ti = -1;
    const Clip* c = p_.find(id, &ti);
    if (!c || !writable(ti) || !(speed >= 0.05 && speed <= 20)) return false;
    Project q = p_;
    Track& t = q.tracks[std::size_t(ti)];
    std::size_t i = index_of(t, id);
    Clip n = t.clips[i];
    Us src = n.out() - n.in; // the same source plays faster or slower
    n.speed = speed;
    n.length = std::max<Us>(1, Us(std::llround(double(src) / speed)));
    if (!fits_media(q, n)) return false;
    // keep the rest of the track where it is: the clip may only grow into a gap
    if (i + 1 < t.clips.size() && n.end() > t.clips[i + 1].start) return false;
    n.fade_in = std::min(n.fade_in, n.length);
    n.fade_out = std::min(n.fade_out, n.length);
    t.clips[i] = n;
    return commit(std::move(q));
}

bool Editor::set_transition(std::uint64_t id, Transition tr) {
    int ti = -1;
    const Clip* c = p_.find(id, &ti);
    if (!c || !writable(ti) || tr.length < 0 || tr.length > c->length) return false;
    if (tr.kind == TransitionKind::Stinger && !p_.find_media(tr.stinger)) return false;
    if (tr.kind == TransitionKind::Cut) tr.length = 0;
    Project q = p_;
    q.find(id)->transition = std::move(tr);
    return commit(std::move(q));
}

bool Editor::set_fades(std::uint64_t id, Us in, Us out) {
    int ti = -1;
    const Clip* c = p_.find(id, &ti);
    if (!c || !writable(ti) || in < 0 || out < 0 || in + out > c->length) return false;
    Project q = p_;
    Clip* n = q.find(id);
    n->fade_in = in;
    n->fade_out = out;
    return commit(std::move(q));
}

bool Editor::set_key(std::uint64_t id, bool volume, Key k) {
    int ti = -1;
    const Clip* c = p_.find(id, &ti);
    if (!c || !writable(ti) || k.at < 0 || k.at > c->length || !(k.value >= 0 && k.value <= 4)) return false;
    Project q = p_;
    auto& keys = volume ? q.find(id)->volume : q.find(id)->opacity;
    auto it = std::find_if(keys.begin(), keys.end(), [&](const Key& o) { return o.at >= k.at; });
    if (it != keys.end() && it->at == k.at) it->value = k.value;
    else keys.insert(it, k);
    return commit(std::move(q));
}

bool Editor::set_card(std::uint64_t id, Card card) {
    int ti = -1;
    const Clip* c = p_.find(id, &ti);
    if (!c || !writable(ti) || !c->card) return false;
    Project q = p_;
    Clip* n = q.find(id);
    n->label = card.text.empty() ? card.style : card.text;
    n->card = std::move(card);
    return commit(std::move(q));
}

bool Editor::set_track(int track, bool mute, bool locked) {
    if (track < 0 || std::size_t(track) >= p_.tracks.size()) return false;
    Project q = p_;
    q.tracks[std::size_t(track)].mute = mute;
    q.tracks[std::size_t(track)].locked = locked;
    return commit(std::move(q));
}

void Editor::add_marker(Us at, std::string label) {
    Project q = p_;
    auto it = std::find_if(q.markers.begin(), q.markers.end(), [&](const Marker& m) { return m.at >= at; });
    if (it != q.markers.end() && it->at == at) it->label = std::move(label);
    else q.markers.insert(it, {at, std::move(label)});
    commit(std::move(q));
}

bool Editor::remove_marker(Us at) {
    Project q = p_;
    auto it = std::find_if(q.markers.begin(), q.markers.end(), [&](const Marker& m) { return m.at == at; });
    if (it == q.markers.end()) return false;
    q.markers.erase(it);
    return commit(std::move(q));
}

void Editor::set_in_out(Us in, Us out) {
    Project q = p_;
    q.in = in;
    q.out = out;
    if (q.in >= 0 && q.out >= 0 && q.out < q.in) std::swap(q.in, q.out);
    commit(std::move(q));
}

void Editor::set_title(std::string t) {
    Project q = p_;
    q.title = std::move(t);
    commit(std::move(q));
}

void Editor::set_format(const Format& f) {
    Project q = p_;
    q.format = f;
    commit(std::move(q));
}

Us Editor::snap(Us t, Us range, std::uint64_t skip, Us extra) const {
    Us best = t;
    Us dist = range + 1;
    auto look = [&](Us at) {
        Us d = at > t ? at - t : t - at;
        if (d <= range && d < dist) {
            dist = d;
            best = at;
        }
    };
    look(0);
    if (extra >= 0) look(extra);
    for (const auto& m : p_.markers) look(m.at);
    for (const auto& tr : p_.tracks)
        for (const auto& c : tr.clips) {
            if (c.id == skip) continue;
            look(c.start);
            look(c.end());
        }
    return best;
}

// --- JSON ---------------------------------------------------------------------------

namespace {

json::Value keys_json(const std::vector<Key>& keys) {
    json::Value a = json::Value::array();
    for (const auto& k : keys) {
        json::Value p = json::Value::array();
        p.push(k.at);
        p.push(k.value);
        a.push(std::move(p));
    }
    return a;
}

std::vector<Key> keys_from(const json::Value& v) {
    std::vector<Key> keys;
    for (const auto& p : v.items())
        if (p.size() == 2) keys.push_back({p.items()[0].as_int(), p.items()[1].as_number(1)});
    std::sort(keys.begin(), keys.end(), [](const Key& a, const Key& b) { return a.at < b.at; });
    return keys;
}

/// Copies the members of `extra` that `out` doesn't have yet.
void add_extra(json::Value& out, const json::Value& extra) {
    for (const auto& [k, v] : extra.members())
        if (!out.find(k)) out[k] = v;
}

/// The members of `in` that aren't in `known`.
json::Value rest(const json::Value& in, std::initializer_list<std::string_view> known) {
    json::Value e;
    for (const auto& [k, v] : in.members())
        if (std::find(known.begin(), known.end(), k) == known.end()) e[k] = v;
    return e;
}

std::string hex_colour(std::uint32_t c) {
    char b[8];
    std::snprintf(b, sizeof b, "%06X", unsigned(c & 0xFFFFFF));
    return b;
}

std::uint32_t parse_colour(const std::string& s, std::uint32_t def) {
    if (s.size() != 6) return def;
    std::uint32_t v = 0;
    for (char ch : s) {
        v <<= 4;
        if (ch >= '0' && ch <= '9') v |= std::uint32_t(ch - '0');
        else if (ch >= 'a' && ch <= 'f') v |= std::uint32_t(ch - 'a' + 10);
        else if (ch >= 'A' && ch <= 'F') v |= std::uint32_t(ch - 'A' + 10);
        else return def;
    }
    return v;
}

template <class E>
std::optional<E> enum_from(const std::string& s, std::initializer_list<E> all) {
    for (E e : all)
        if (s == to_string(e)) return e;
    return std::nullopt;
}

} // namespace

json::Value to_json(const Project& p) {
    json::Value o;
    o["app"] = "playplay-star-edit";
    o["version"] = p.version;
    o["title"] = p.title;
    json::Value& v = o["video"];
    v["width"] = p.format.width;
    v["height"] = p.format.height;
    v["fps"] = std::to_string(p.format.fps_num) + "/" + std::to_string(p.format.fps_den);
    v["sampleRate"] = p.format.sample_rate;
    json::Value& media = o["media"];
    media = json::Value::array();
    for (const auto& m : p.media) {
        json::Value j;
        j["id"] = m.id;
        j["path"] = m.path;
        j["name"] = m.name;
        j["kind"] = to_string(m.kind);
        j["length"] = m.length;
        add_extra(j, m.extra);
        media.push(std::move(j));
    }
    json::Value& tracks = o["tracks"];
    tracks = json::Value::array();
    for (const auto& t : p.tracks) {
        json::Value tj;
        tj["name"] = t.name;
        tj["kind"] = to_string(t.kind);
        tj["mute"] = t.mute;
        tj["locked"] = t.locked;
        json::Value& clips = tj["clips"];
        clips = json::Value::array();
        for (const auto& c : t.clips) {
            json::Value cj;
            cj["id"] = std::int64_t(c.id);
            if (!c.media.empty()) cj["media"] = c.media;
            cj["start"] = c.start;
            cj["in"] = c.in;
            cj["length"] = c.length;
            if (c.speed != 1) cj["speed"] = c.speed;
            if (!c.label.empty()) cj["label"] = c.label;
            if (!c.opacity.empty()) cj["opacity"] = keys_json(c.opacity);
            if (!c.volume.empty()) cj["volume"] = keys_json(c.volume);
            if (c.fade_in) cj["fadeIn"] = c.fade_in;
            if (c.fade_out) cj["fadeOut"] = c.fade_out;
            if (c.transition.kind != TransitionKind::Cut) {
                json::Value& tr = cj["transition"];
                tr["kind"] = to_string(c.transition.kind);
                tr["length"] = c.transition.length;
                if (!c.transition.stinger.empty()) tr["stinger"] = c.transition.stinger;
            }
            if (c.card) {
                json::Value& cd = cj["card"];
                cd["style"] = c.card->style;
                cd["text"] = c.card->text;
                if (!c.card->sub.empty()) cd["sub"] = c.card->sub;
                cd["colour"] = hex_colour(c.card->colour);
            }
            add_extra(cj, c.extra);
            clips.push(std::move(cj));
        }
        tracks.push(std::move(tj));
    }
    json::Value& markers = o["markers"];
    markers = json::Value::array();
    for (const auto& m : p.markers) {
        json::Value mj;
        mj["at"] = m.at;
        if (!m.label.empty()) mj["label"] = m.label;
        markers.push(std::move(mj));
    }
    if (p.in >= 0) o["in"] = p.in;
    if (p.out >= 0) o["out"] = p.out;
    o["nextId"] = std::int64_t(p.next_id);
    add_extra(o, p.extra);
    return o;
}

std::optional<Project> from_json(const json::Value& o, std::string* error) {
    auto fail = [&](std::string why) -> std::optional<Project> {
        if (error) *error = std::move(why);
        return std::nullopt;
    };
    if (!o.is_object()) return fail("not a project");
    Project p;
    p.version = int(o["version"].as_int(1));
    if (p.version > 1) return fail("made by a newer Star Edit (version " + std::to_string(p.version) + ")");
    p.title = o["title"].str("Untitled");
    const json::Value& v = o["video"];
    p.format.width = int(v["width"].as_int(1920));
    p.format.height = int(v["height"].as_int(1080));
    p.format.sample_rate = int(v["sampleRate"].as_int(48000));
    std::string fps = v["fps"].str("30000/1001");
    if (auto slash = fps.find('/'); slash != std::string::npos) {
        p.format.fps_num = std::atoi(fps.substr(0, slash).c_str());
        p.format.fps_den = std::atoi(fps.substr(slash + 1).c_str());
    } else {
        p.format.fps_num = std::atoi(fps.c_str());
        p.format.fps_den = 1;
    }
    if (p.format.width <= 0 || p.format.height <= 0 || p.format.width > 16384 || p.format.height > 16384 ||
        p.format.fps_num <= 0 || p.format.fps_den <= 0)
        return fail("bad video format");
    for (const auto& m : o["media"].items()) {
        Media md;
        md.id = m["id"].str();
        md.path = m["path"].str();
        md.name = m["name"].str();
        md.kind = enum_from(m["kind"].str(), {MediaKind::Video, MediaKind::Audio, MediaKind::Image})
                      .value_or(MediaKind::Video);
        md.length = m["length"].as_int();
        md.extra = rest(m, {"id", "path", "name", "kind", "length"});
        if (md.id.empty()) return fail("media without an id");
        if (p.find_media(md.id)) return fail("media id used twice: " + md.id);
        p.media.push_back(std::move(md));
    }
    std::uint64_t top = 0;
    for (const auto& t : o["tracks"].items()) {
        Track tr;
        tr.name = t["name"].str();
        tr.kind = enum_from(t["kind"].str(), {TrackKind::Video, TrackKind::Overlay, TrackKind::Voice, TrackKind::Music,
                                              TrackKind::Effects})
                      .value_or(TrackKind::Video);
        tr.mute = t["mute"].as_bool();
        tr.locked = t["locked"].as_bool();
        for (const auto& c : t["clips"].items()) {
            Clip cl;
            cl.id = std::uint64_t(c["id"].as_int());
            cl.media = c["media"].str();
            cl.start = c["start"].as_int();
            cl.in = c["in"].as_int();
            cl.length = c["length"].as_int();
            cl.speed = c["speed"].as_number(1);
            cl.label = c["label"].str();
            cl.opacity = keys_from(c["opacity"]);
            cl.volume = keys_from(c["volume"]);
            cl.fade_in = c["fadeIn"].as_int();
            cl.fade_out = c["fadeOut"].as_int();
            if (const json::Value* tj = c.find("transition")) {
                cl.transition.kind =
                    enum_from((*tj)["kind"].str(), {TransitionKind::Cut, TransitionKind::Dissolve, TransitionKind::Dip,
                                                    TransitionKind::Wipe, TransitionKind::Stinger})
                        .value_or(TransitionKind::Dissolve);
                cl.transition.length = (*tj)["length"].as_int();
                cl.transition.stinger = (*tj)["stinger"].str();
            }
            if (const json::Value* cd = c.find("card")) {
                Card card;
                card.style = (*cd)["style"].str("title");
                card.text = (*cd)["text"].str();
                card.sub = (*cd)["sub"].str();
                card.colour = parse_colour((*cd)["colour"].str(), card.colour);
                cl.card = std::move(card);
            }
            cl.extra = rest(c, {"id", "media", "start", "in", "length", "speed", "label", "opacity", "volume",
                                "fadeIn", "fadeOut", "transition", "card"});
            if (cl.id == 0) return fail("clip without an id on track " + tr.name);
            if (cl.length <= 0 || cl.start < 0 || !(cl.speed > 0)) return fail("bad clip " + std::to_string(cl.id));
            if (!cl.card && !p.find_media(cl.media))
                return fail("clip " + std::to_string(cl.id) + " uses missing media " + cl.media);
            if (p.find(cl.id)) return fail("clip id used twice: " + std::to_string(cl.id));
            for (const auto& other : tr.clips)
                if (other.id == cl.id) return fail("clip id used twice: " + std::to_string(cl.id));
            top = std::max(top, cl.id);
            tr.clips.push_back(std::move(cl));
        }
        sort_clips(tr);
        for (std::size_t k = 1; k < tr.clips.size(); ++k)
            if (tr.clips[k].start < tr.clips[k - 1].end()) return fail("clips overlap on track " + tr.name);
        p.tracks.push_back(std::move(tr));
    }
    for (const auto& m : o["markers"].items()) p.markers.push_back({m["at"].as_int(), m["label"].str()});
    std::sort(p.markers.begin(), p.markers.end(), [](const Marker& a, const Marker& b) { return a.at < b.at; });
    p.in = o.find("in") ? o["in"].as_int(-1) : -1;
    p.out = o.find("out") ? o["out"].as_int(-1) : -1;
    p.next_id = std::max<std::uint64_t>(std::uint64_t(o["nextId"].as_int(1)), top + 1);
    p.extra = rest(o, {"app", "version", "title", "video", "media", "tracks", "markers", "in", "out", "nextId"});
    return p;
}

bool save_project(const Project& p, const std::string& path, std::string* error) {
    std::string bytes = zip::write({{"project.json", json::dump(to_json(p), 2) + "\n"}});
    std::string tmp = path + ".new";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f || !f.write(bytes.data(), std::streamsize(bytes.size())) || !f.flush()) {
            if (error) *error = "can't write " + tmp;
            return false;
        }
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        if (error) *error = "can't replace " + path;
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

std::optional<Project> load_project(const std::string& path, std::string* error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        if (error) *error = "can't open " + path;
        return std::nullopt;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    std::string bytes = ss.str();
    std::string text;
    auto first = bytes.find_first_not_of(" \t\r\n");
    if (first != std::string::npos && bytes[first] == '{') {
        text = std::move(bytes); // a bare project.json
    } else {
        std::string why;
        auto entries = zip::read(bytes, &why);
        if (!entries) {
            if (error) *error = why;
            return std::nullopt;
        }
        bool found = false;
        for (auto& e : *entries)
            if (e.name == "project.json") {
                text = std::move(e.data);
                found = true;
            }
        if (!found) {
            if (error) *error = "no project.json inside";
            return std::nullopt;
        }
    }
    json::ParseError pe;
    auto v = json::parse(text, &pe);
    if (!v) {
        if (error) *error = "project.json: " + pe.reason + " at byte " + std::to_string(pe.offset);
        return std::nullopt;
    }
    return from_json(*v, error);
}

std::string timecode(Us t, const Format& f) {
    if (t < 0) t = 0;
    std::int64_t n = f.frame_number(t);
    std::int64_t fps = std::max<std::int64_t>(1, std::llround(double(f.fps_num) / f.fps_den));
    std::int64_t ff = n % fps, s = n / fps;
    char b[96];
    std::snprintf(b, sizeof b, "%02lld:%02lld:%02lld:%02lld", static_cast<long long>(s / 3600),
                  static_cast<long long>(s / 60 % 60), static_cast<long long>(s % 60), static_cast<long long>(ff));
    return b;
}

// ---- PlayPlay Studio scene clips ----

std::optional<SceneLink> scene_link(const Clip& c) {
    const json::Value* sc = c.extra.find("scene");
    if (!sc || !sc->is_object())
        return std::nullopt;
    SceneLink l;
    l.studio = (*sc)["studio"].str();
    l.shot = (*sc)["shot"].str();
    l.name = (*sc)["name"].str();
    const json::Value& st = (*sc)["state"];
    l.state = st.is_number() ? std::to_string(st.as_int()) : st.str();
    l.key = (*sc)["key"].str();
    if (l.studio.empty() || l.shot.empty())
        return std::nullopt;
    return l;
}

const std::vector<SceneTool>& scene_tools() {
    static const std::vector<SceneTool> tools = {
        {"Day", {"relight", "0.85"}},       {"Night", {"relight", "0.1"}},
        {"Warmer", {"regrade", "warmer"}},  {"Cooler", {"regrade", "cooler"}},
        {"Punchy", {"regrade", "punchy"}},  {"Push in", {"push"}},
        {"Pull out", {"pull"}},             {"Sparks", {"fx", "sparks", "0.3", "0", "0.4", "0.5"}},
        {"Rain", {"fx", "rain"}},           {"Clear FX", {"nofx"}},
        {"Undo", {"undo"}},                 {"Redo", {"redo"}},
    };
    return tools;
}

std::vector<std::vector<std::string>> scene_commands(const SceneLink& link, const std::string& project_path,
                                                     const std::vector<std::string>& change, std::string anim_dir) {
    if (anim_dir.empty()) {
        const char* env = std::getenv("PLAYPLAY_ANIM");
        anim_dir = env && *env ? env : "/usr/share/playplay/anim";
    }
    const std::string studio_py = anim_dir + "/studio.py";
    const char* py_env = std::getenv("PLAYPLAY_PYTHON"); // a venv with moderngl, if not the system one
    const std::string py = py_env && *py_env ? py_env : "python3";
    std::vector<std::vector<std::string>> out;
    if (!change.empty()) {
        std::vector<std::string> c = {py, studio_py};
        if (change[0] == "undo" || change[0] == "redo" || change[0] == "checkout") {
            c.push_back(change[0]);
            c.push_back(link.studio);
            c.insert(c.end(), change.begin() + 1, change.end());
        } else {
            c.insert(c.end(), {"mod", link.studio, link.shot});
            c.insert(c.end(), change.begin(), change.end());
        }
        out.push_back(std::move(c));
    }
    if (!change.empty() && change[0] != "undo" && change[0] != "redo" && change[0] != "checkout")
        out.push_back({py, studio_py, "rerender", link.studio, link.shot, "--edit", project_path});
    else // a step through history can touch any shot: render them all (unchanged ones come from the cache)
        out.push_back({py, studio_py, "render", link.studio, "--edit", project_path});
    return out;
}

} // namespace playplay::edit
