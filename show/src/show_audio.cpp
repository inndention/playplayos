// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/show/show_audio.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>

namespace playplay::show {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kMaxBlock = 4800; // the most one mix call does

bool fail(std::string* e, std::string why) {
    if (e)
        *e = std::move(why);
    return false;
}

std::string lower(std::string s) {
    for (char& c : s)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

} // namespace

ShowAudio::ShowAudio() {
    mx_.add_channel("gary", Bus::TxMain);
    mx_.add_channel("vixen", Bus::TxMain);
    mx_.add_channel("caller", Bus::TxMain, true);
    mx_.add_channel("talkback", Bus::TalkbackIfb);
    mx_.add_channel("radio", Bus::RadioDownTheDial);
    players_.resize(mx_.channels());
    in_.resize(mx_.channels());
    live_in_.resize(mx_.channels());
    live_head_.assign(mx_.channels(), 0);
}

ShowAudio::~ShowAudio() {
    stop_live();
    std::lock_guard<std::mutex> g(m_);
    close_stems_locked();
}

std::vector<std::string> ShowAudio::channel_names() const {
    std::lock_guard<std::mutex> g(m_);
    std::vector<std::string> v;
    for (std::size_t i = 0; i < mx_.channels(); ++i)
        v.push_back(mx_.channel(int(i)).name);
    return v;
}

int ShowAudio::find(const std::string& channel, std::string* error) const {
    const int i = mx_.find(channel);
    if (i < 0)
        fail(error, "there's no channel called " + channel + " (gary, vixen, caller, talkback, radio)");
    return i;
}

bool ShowAudio::play(const std::string& channel, std::shared_ptr<const WavClip> clip, const std::string& label,
                     bool loop, std::string* error) {
    if (!clip || clip->frames() == 0)
        return fail(error, label + " has no sound in it");
    if (clip->rate != kRate)
        return fail(error, label + " is " + std::to_string(clip->rate) + " Hz; the show runs at 48000 Hz");
    std::lock_guard<std::mutex> g(m_);
    const int i = find(channel, error);
    if (i < 0)
        return false;
    Player& p = players_[std::size_t(i)];
    p.clip = std::move(clip);
    p.label = label;
    p.loop = loop;
    p.at = 0;
    p.playing = true;
    p.fade_left = p.fade_len = 0;
    return true;
}

bool ShowAudio::play_file(const std::string& channel, const std::string& path, bool loop, std::string* error) {
    auto c = read_wav(path, error);
    if (!c)
        return false;
    return play(channel, std::make_shared<const WavClip>(std::move(*c)), fs::path(path).filename().string(), loop,
                error);
}

bool ShowAudio::stop(const std::string& channel, std::string* error) {
    std::lock_guard<std::mutex> g(m_);
    const int i = find(channel, error);
    if (i < 0)
        return false;
    players_[std::size_t(i)].playing = false;
    return true;
}

bool ShowAudio::flush(const std::string& channel, std::uint32_t fade_samples, std::string* error) {
    std::lock_guard<std::mutex> g(m_);
    const int i = find(channel, error);
    if (i < 0)
        return false;
    Player& p = players_[std::size_t(i)];
    live_in_[std::size_t(i)].clear();
    live_head_[std::size_t(i)] = 0;
    if (!p.playing) {
        if (error)
            *error = channel + " isn't playing anything";
        return false;
    }
    if (fade_samples == 0) {
        p.playing = false;
        p.fade_left = p.fade_len = 0;
    } else if (p.fade_len == 0 || fade_samples < p.fade_left) {
        p.fade_left = p.fade_len = fade_samples;
    }
    return true;
}

bool ShowAudio::feed(const std::string& channel, const float* mono, std::size_t frames, std::string* error) {
    constexpr std::size_t kMaxWaiting = std::size_t(kRate) * 2;
    std::lock_guard<std::mutex> g(m_);
    const int i = find(channel, error);
    if (i < 0)
        return false;
    std::vector<float>& q = live_in_[std::size_t(i)];
    std::size_t& head = live_head_[std::size_t(i)];
    if (head > 0 && head * 2 >= q.size()) {
        q.erase(q.begin(), q.begin() + std::ptrdiff_t(head));
        head = 0;
    }
    q.insert(q.end(), mono, mono + frames);
    const std::size_t waiting = q.size() - head;
    if (waiting > kMaxWaiting) {
        live_dropped_ += waiting - kMaxWaiting;
        head += waiting - kMaxWaiting;
    }
    return true;
}

std::uint64_t ShowAudio::feed_dropped() const {
    std::lock_guard<std::mutex> g(m_);
    return live_dropped_;
}

bool ShowAudio::set_gain_db(const std::string& channel, double db, std::uint32_t ramp_ms, std::string* error) {
    std::lock_guard<std::mutex> g(m_);
    const int i = find(channel, error);
    if (i < 0)
        return false;
    mx_.set_gain(i, db_to_gain(db), ramp_ms * std::uint32_t(kRate / 1000));
    return true;
}

void ShowAudio::set_bleed_db(double db, std::uint32_t ramp_ms) {
    std::lock_guard<std::mutex> g(m_);
    mx_.set_bleed(db_to_gain(db), ramp_ms * std::uint32_t(kRate / 1000));
}

double ShowAudio::bleed_db() const {
    std::lock_guard<std::mutex> g(m_);
    return gain_to_db(mx_.bleed().target());
}

double ShowAudio::gain_db(const std::string& channel) const {
    std::lock_guard<std::mutex> g(m_);
    const int i = mx_.find(channel);
    return i < 0 ? -96.0 : gain_to_db(mx_.channel(i).gain.target());
}

PlayerState ShowAudio::player(const std::string& channel) const {
    std::lock_guard<std::mutex> g(m_);
    PlayerState s;
    const int i = mx_.find(channel);
    if (i < 0)
        return s;
    const Player& p = players_[std::size_t(i)];
    s.file = p.label;
    s.playing = p.playing;
    s.loop = p.loop;
    s.at = p.at;
    s.length = p.clip ? p.clip->frames() : 0;
    return s;
}

bool ShowAudio::start_recording(const std::string& archive, const std::string& date, std::uint64_t time_ref,
                                bool buses, std::string* error) {
    if (date.size() != 10 || date[4] != '-' || date[7] != '-' ||
        !std::all_of(date.begin(), date.end(), [](char c) { return (c >= '0' && c <= '9') || c == '-'; }))
        return fail(error, "the date folder must look like 2026-12-16");
    std::lock_guard<std::mutex> g(m_);
    if (!iso_.empty())
        return fail(error, "already recording");
    const fs::path dir = fs::path(archive) / date / "stems";
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
        return fail(error, "can't make " + dir.string() + ": " + ec.message());
    std::vector<std::string> names;
    for (std::size_t i = 0; i < mx_.channels(); ++i)
        names.push_back(lower(mx_.channel(int(i)).name) + "_iso");
    if (buses)
        for (int b = 0; b < kBusCount; ++b)
            names.push_back(lower(bus_name(Bus(b))));
    // The first take number none of the stems has yet.
    int take = 1;
    for (;; ++take) {
        bool clash = false;
        for (const auto& n : names)
            clash = clash || fs::exists(dir / (n + (take > 1 ? "_take" + std::to_string(take) : "") + ".wav"));
        if (!clash)
            break;
    }
    stems_.clear();
    record_error_.clear();
    for (std::size_t k = 0; k < names.size(); ++k) {
        const std::string path = (dir / (names[k] + (take > 1 ? "_take" + std::to_string(take) : "") + ".wav")).string();
        auto w = std::make_unique<WavWriter>();
        const std::string what = k < mx_.channels() ? mx_.channel(int(k)).name + " ISO" : names[k];
        if (!w->open(path, kRate, kBusChannels, time_ref, what + ", " + date, error)) {
            close_stems_locked();
            return false;
        }
        stems_.push_back({k < mx_.channels() ? mx_.channel(int(k)).name : bus_name(Bus(k - mx_.channels())), path, 0});
        (k < mx_.channels() ? iso_ : bus_rec_).push_back(std::move(w));
    }
    return true;
}

void ShowAudio::close_stems_locked() {
    std::size_t k = 0;
    for (auto* group : {&iso_, &bus_rec_})
        for (auto& w : *group) {
            if (k < stems_.size())
                stems_[k].frames = w->frames();
            if (!w->close() && record_error_.empty())
                record_error_ = "couldn't finish " + w->path();
            ++k;
        }
    iso_.clear();
    bus_rec_.clear();
}

bool ShowAudio::stop_recording(std::string* error) {
    std::lock_guard<std::mutex> g(m_);
    if (iso_.empty())
        return fail(error, "not recording");
    close_stems_locked();
    if (!record_error_.empty())
        return fail(error, record_error_);
    return true;
}

bool ShowAudio::recording() const {
    std::lock_guard<std::mutex> g(m_);
    return !iso_.empty();
}

std::vector<StemFile> ShowAudio::stems() const {
    std::lock_guard<std::mutex> g(m_);
    std::vector<StemFile> v = stems_;
    std::size_t k = 0;
    for (auto* group : {&iso_, &bus_rec_})
        for (auto& w : *group)
            v[k++].frames = w->frames();
    return v;
}

std::string ShowAudio::record_error() const {
    std::lock_guard<std::mutex> g(m_);
    return record_error_;
}

void ShowAudio::step(std::size_t frames) {
    std::lock_guard<std::mutex> g(m_);
    step_locked(frames);
}

void ShowAudio::step_locked(std::size_t frames) {
    std::vector<const float*> ptrs(mx_.channels());
    while (frames > 0) {
        const std::size_t n = std::min(frames, kMaxBlock);
        for (std::size_t c = 0; c < players_.size(); ++c) {
            Player& p = players_[c];
            std::vector<float>& buf = in_[c];
            buf.assign(n * kBusChannels, 0.0f);
            ptrs[c] = buf.data();
            std::vector<float>& live = live_in_[c];
            std::size_t& head = live_head_[c];
            if (head < live.size()) {
                const std::size_t take = std::min(n, live.size() - head);
                for (std::size_t f = 0; f < take; ++f) {
                    buf[f * 2] = live[head + f];
                    buf[f * 2 + 1] = live[head + f];
                }
                head += take;
                if (head == live.size()) {
                    live.clear();
                    head = 0;
                }
            }
            if (!p.playing || !p.clip)
                continue;
            const WavClip& clip = *p.clip;
            const std::size_t len = clip.frames();
            const std::size_t ch = std::size_t(clip.channels);
            for (std::size_t f = 0; f < n; ++f) {
                if (p.at >= len) {
                    if (!p.loop) {
                        p.playing = false;
                        break;
                    }
                    p.at = 0;
                }
                const float* s = clip.samples.data() + p.at * ch;
                float k = 1.0f;
                if (p.fade_len > 0) {
                    if (p.fade_left == 0) {
                        p.playing = false;
                        p.fade_len = 0;
                        break;
                    }
                    k = float(p.fade_left) / float(p.fade_len);
                    --p.fade_left;
                }
                buf[f * 2] += s[0] * k;
                buf[f * 2 + 1] += (ch > 1 ? s[1] : s[0]) * k;
                ++p.at;
            }
            if (p.playing && p.fade_len > 0 && p.fade_left == 0) {
                p.playing = false;
                p.fade_len = 0;
            }
            if (p.playing && !p.loop && p.at >= len)
                p.playing = false;
        }
        mx_.mix(ptrs, n);
        if (!iso_.empty()) {
            bool ok = true;
            for (std::size_t c = 0; c < iso_.size(); ++c)
                ok = iso_[c]->write(in_[c].data(), n) && ok;
            for (std::size_t b = 0; b < bus_rec_.size(); ++b)
                ok = bus_rec_[b]->write(mx_.bus(Bus(b)), n) && ok;
            if (!ok) {
                record_error_ = "a stem stopped writing (the disk may be full); the take was closed";
                close_stems_locked();
            }
        }
        if (tap_)
            tap_(mx_);
        for (const auto& t : taps_)
            t.second(mx_);
        pos_ += n;
        frames -= n;
    }
}

std::uint64_t ShowAudio::position() const {
    std::lock_guard<std::mutex> g(m_);
    return pos_;
}

std::uint64_t ShowAudio::samples_at_frame(std::uint64_t frame_index, int fps_num, int fps_den) noexcept {
    if (fps_num <= 0 || fps_den <= 0)
        return 0;
    return frame_index * std::uint64_t(kRate) * std::uint64_t(fps_den) / std::uint64_t(fps_num);
}

void ShowAudio::step_to_frame(std::uint64_t frame_index, int fps_num, int fps_den) {
    std::lock_guard<std::mutex> g(m_);
    const std::uint64_t want = samples_at_frame(frame_index, fps_num, fps_den);
    if (want > pos_)
        step_locked(std::size_t(want - pos_));
}

void ShowAudio::set_tap(Tap t) {
    std::lock_guard<std::mutex> g(m_);
    tap_ = std::move(t);
}

int ShowAudio::add_tap(Tap t) {
    std::lock_guard<std::mutex> g(m_);
    taps_.emplace_back(next_tap_, std::move(t));
    return next_tap_++;
}

void ShowAudio::remove_tap(int id) {
    std::lock_guard<std::mutex> g(m_);
    taps_.erase(std::remove_if(taps_.begin(), taps_.end(), [id](const auto& t) { return t.first == id; }),
                taps_.end());
}

std::vector<BusMeter> ShowAudio::take_meters() {
    std::lock_guard<std::mutex> g(m_);
    std::vector<BusMeter> v;
    for (int b = 0; b < kBusCount; ++b)
        v.push_back(mx_.take_meter(Bus(b)));
    return v;
}

bool ShowAudio::start_live(std::string* error) {
    if (live_.load())
        return fail(error, "already running live");
    quit_ = false;
    live_ = true;
    thread_ = std::thread([this] { live_loop(); });
    return true;
}

void ShowAudio::stop_live() {
    quit_ = true;
    if (thread_.joinable())
        thread_.join();
    live_ = false;
}

void ShowAudio::live_loop() {
    using clock = std::chrono::steady_clock;
    const auto block = std::chrono::microseconds(1000000LL * std::int64_t(kLiveBlock) / kRate);
    auto due = clock::now();
    while (!quit_.load()) {
        step(kLiveBlock);
        due += block;
        const auto now = clock::now();
        if (now > due + block) {
            // More than a block behind: count it and start the clock again
            // from now rather than rushing to catch up.
            xruns_.fetch_add(1);
            due = now;
        }
        std::this_thread::sleep_until(due);
    }
}

} // namespace playplay::show
