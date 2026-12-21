// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors

#include "playplay/show/callin.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace playplay::show {

namespace {

constexpr double kPi = 3.14159265358979323846;

bool fail(std::string* e, std::string why) {
    if (e)
        *e = std::move(why);
    return false;
}

double ms_between(std::chrono::steady_clock::time_point a, std::chrono::steady_clock::time_point b) {
    return std::chrono::duration<double, std::milli>(b - a).count();
}

} // namespace

// ---- EnergyVad ----

VadEvent EnergyVad::push(const float* mono, std::size_t n) {
    if (n == 0)
        return VadEvent::None;
    double sum = 0;
    std::size_t crossings = 0;
    for (std::size_t i = 0; i < n; ++i) {
        sum += double(mono[i]) * mono[i];
        if (i > 0 && ((mono[i - 1] < 0) != (mono[i] < 0)))
            ++crossings;
    }
    const double rms = std::sqrt(sum / double(n));
    level_ = std::max(-96.0, 20 * std::log10(rms + 1e-12));
    const double zcr = double(crossings) / double(n);
    voiced_ = level_ >= o_.min_db && level_ >= floor_ + o_.above_floor_db && zcr < 0.35;
    if (!voiced_ && !speaking_) {
        // The line's noise: falls quickly, rises slowly, so a voice doesn't
        // drag it up.
        floor_ += (level_ - floor_) * (level_ < floor_ ? 0.5 : 0.05);
        floor_ = std::clamp(floor_, -90.0, -20.0);
    }
    if (voiced_) {
        ++run_;
        quiet_ = 0;
        if (!speaking_ && run_ >= o_.onset_chunks) {
            speaking_ = true;
            return VadEvent::Start;
        }
        return VadEvent::None;
    }
    run_ = 0;
    if (speaking_ && ++quiet_ >= o_.hangover_chunks) {
        speaking_ = false;
        quiet_ = 0;
        return VadEvent::End;
    }
    return VadEvent::None;
}

void EnergyVad::reset() {
    level_ = -96;
    floor_ = -60;
    speaking_ = voiced_ = false;
    run_ = quiet_ = 0;
}

// ---- Resampler ----

Resampler::Resampler(int in_rate, int out_rate) {
    if (in_rate <= 0 || out_rate <= 0)
        return;
    up_ = out_rate >= in_rate;
    const int hi = std::max(in_rate, out_rate), lo = std::min(in_rate, out_rate);
    if (hi % lo != 0)
        return;
    factor_ = hi / lo;
    constexpr int kHalf = 16; // inputs on each side of an up-sampled output
    const std::size_t T = std::size_t(2 * kHalf * factor_);
    taps_.resize(T);
    const double fc = 0.5 / factor_ * 0.9; // cycles a sample at the high rate
    const double mid = double(T - 1) / 2;
    double total = 0;
    for (std::size_t i = 0; i < T; ++i) {
        const double x = double(i) - mid;
        const double s = x == 0 ? 2 * fc : std::sin(2 * kPi * fc * x) / (kPi * x);
        const double w = 0.42 - 0.5 * std::cos(2 * kPi * double(i) / double(T - 1)) +
                         0.08 * std::cos(4 * kPi * double(i) / double(T - 1));
        taps_[i] = float(s * w);
        total += s * w;
    }
    const double want = up_ ? factor_ : 1.0;
    for (float& t : taps_)
        t = float(t * want / total);
    width_ = up_ ? std::size_t(2 * kHalf) : T;
    hist_.assign(width_, 0.0f);
}

void Resampler::reset() {
    std::fill(hist_.begin(), hist_.end(), 0.0f);
    phase_ = 0;
}

void Resampler::process(const float* in, std::size_t n, std::vector<float>& out) {
    if (!ok())
        return;
    const std::size_t F = std::size_t(factor_);
    for (std::size_t i = 0; i < n; ++i) {
        std::memmove(hist_.data(), hist_.data() + 1, (width_ - 1) * sizeof(float));
        hist_[width_ - 1] = in[i];
        if (up_) {
            for (std::size_t p = 0; p < F; ++p) {
                float y = 0;
                for (std::size_t k = 0; k < width_; ++k)
                    y += taps_[p + k * F] * hist_[width_ - 1 - k];
                out.push_back(y);
            }
        } else if (++phase_ >= factor_) {
            phase_ = 0;
            float y = 0;
            for (std::size_t k = 0; k < width_; ++k)
                y += taps_[k] * hist_[width_ - 1 - k];
            out.push_back(y);
        }
    }
}

// ---- AudioSocket ----

namespace audiosocket {

std::vector<std::uint8_t> encode(std::uint8_t kind, const void* data, std::size_t n) {
    std::vector<std::uint8_t> f(3 + n);
    f[0] = kind;
    f[1] = std::uint8_t((n >> 8) & 0xff);
    f[2] = std::uint8_t(n & 0xff);
    if (n)
        std::memcpy(f.data() + 3, data, n);
    return f;
}

std::vector<std::uint8_t> encode_slin(const float* mono, std::size_t n) {
    std::vector<std::uint8_t> pcm(n * 2);
    for (std::size_t i = 0; i < n; ++i) {
        const float v = std::clamp(mono[i], -1.0f, 1.0f) * 32767.0f;
        const auto s = std::int16_t(std::lround(v));
        const auto u = std::uint16_t(s);
        pcm[i * 2] = std::uint8_t(u & 0xff);
        pcm[i * 2 + 1] = std::uint8_t(u >> 8);
    }
    return encode(Slin, pcm.data(), pcm.size());
}

std::string uuid_text(const std::vector<std::uint8_t>& b) {
    static const char* hex = "0123456789abcdef";
    std::string s;
    for (std::size_t i = 0; i < b.size() && i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            s += '-';
        s += hex[b[i] >> 4];
        s += hex[b[i] & 15];
    }
    return s;
}

void Decoder::push(const std::uint8_t* data, std::size_t n) {
    if (head_ > 65536) {
        buf_.erase(buf_.begin(), buf_.begin() + std::ptrdiff_t(head_));
        head_ = 0;
    }
    buf_.insert(buf_.end(), data, data + n);
}

std::optional<Frame> Decoder::next() {
    if (bad_ || buf_.size() - head_ < 3)
        return std::nullopt;
    const std::size_t len = (std::size_t(buf_[head_ + 1]) << 8) | buf_[head_ + 2];
    if (len > kMaxPayload) {
        bad_ = true;
        return std::nullopt;
    }
    if (buf_.size() - head_ < 3 + len)
        return std::nullopt;
    Frame f;
    f.kind = buf_[head_];
    f.payload.assign(buf_.begin() + std::ptrdiff_t(head_ + 3), buf_.begin() + std::ptrdiff_t(head_ + 3 + len));
    head_ += 3 + len;
    return f;
}

} // namespace audiosocket

// ---- CallBridge ----

struct CallBridge::Line {
    int fd = -1;
    std::string id;
    std::string from;
    std::chrono::steady_clock::time_point since;
    std::atomic<bool> hang{false}, done{false};
    std::atomic<double> level{-96}, floor{-60};
    std::atomic<bool> speaking{false};
    bool announced = false;
    EnergyVad vad;
    Resampler up48{8000, kRate}, up16{8000, 16000};
    std::vector<float> chunk;               ///< 8 kHz samples short of a 20 ms chunk
    std::deque<std::vector<float>> preroll; ///< the last few chunks at 16 kHz
    std::vector<float> speech;              ///< 16 kHz, while the caller talks
    bool was_voiced = false;
    std::chrono::steady_clock::time_point run_at;
    std::thread thread;
};

CallBridge::CallBridge(ShowAudio& audio, CallBridgeOptions o, CallBridgeHooks h)
    : audio_(audio), o_(std::move(o)), h_(std::move(h)) {
    barge_in_.store(o_.barge_in);
}

CallBridge::~CallBridge() { stop(); }

void CallBridge::emit(const std::string& type, const json::Value& data) {
    if (h_.event)
        h_.event(type, data);
}

bool CallBridge::start(std::string* error) {
    if (running_.load())
        return true;
    const auto colon = o_.listen.rfind(':');
    if (colon == std::string::npos)
        return fail(error, "listen needs host:port, like 127.0.0.1:9092");
    const std::string host = o_.listen.substr(0, colon);
    const int want = std::atoi(o_.listen.c_str() + colon + 1);
    if (want < 0 || want > 65535)
        return fail(error, "the port must be 0 to 65535");
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(std::uint16_t(want));
    if (::inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1)
        return fail(error, "the call-in bridge listens on an IPv4 address, not \"" + host + "\"");
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return fail(error, std::string("socket: ") + std::strerror(errno));
    const int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(fd, 4) != 0) {
        const std::string why = std::strerror(errno);
        ::close(fd);
        return fail(error, "can't listen on " + o_.listen + ": " + why);
    }
    socklen_t len = sizeof a;
    ::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len);
    port_ = ntohs(a.sin_port);
    listen_fd_ = fd;
    {
        std::lock_guard<std::mutex> g(m_);
        down_ = std::make_unique<Resampler>(kRate, 8000);
    }
    tap_id_ = audio_.add_tap([this](const BusMatrix& mx) {
        std::lock_guard<std::mutex> g(m_);
        if (!line_)
            return;
        const float* s = mx.bus(Bus::CallerMixMinus);
        const std::size_t n = mx.frames();
        std::vector<float> mono(n), low;
        for (std::size_t i = 0; i < n; ++i)
            mono[i] = 0.5f * (s[i * 2] + s[i * 2 + 1]);
        down_->process(mono.data(), n, low);
        out_8k_.insert(out_8k_.end(), low.begin(), low.end());
        while (out_8k_.size() > 8000) // a second waiting: the line has stalled
            out_8k_.pop_front();
    });
    quit_.store(false);
    running_.store(true);
    accept_thread_ = std::thread([this] { accept_loop(); });
    worker_ = std::thread([this] { worker_loop(); });
    return true;
}

void CallBridge::stop() {
    if (!running_.exchange(false))
        return;
    quit_.store(true);
    if (accept_thread_.joinable())
        accept_thread_.join();
    if (listen_fd_ >= 0)
        ::close(listen_fd_);
    listen_fd_ = -1;
    std::vector<std::shared_ptr<Line>> lines;
    {
        std::lock_guard<std::mutex> g(m_);
        if (line_)
            line_->hang.store(true);
        lines.swap(lines_);
    }
    for (auto& l : lines)
        if (l->thread.joinable())
            l->thread.join();
    audio_.remove_tap(tap_id_);
    work_cv_.notify_all();
    if (worker_.joinable())
        worker_.join();
}

void CallBridge::accept_loop() {
    std::uint64_t n = 0;
    while (!quit_.load()) {
        pollfd p{listen_fd_, POLLIN, 0};
        if (::poll(&p, 1, 100) <= 0)
            continue;
        sockaddr_in peer{};
        socklen_t len = sizeof peer;
        const int fd = ::accept4(listen_fd_, reinterpret_cast<sockaddr*>(&peer), &len, SOCK_CLOEXEC);
        if (fd < 0)
            continue;
        char ip[INET_ADDRSTRLEN] = {};
        ::inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof ip);
        const std::string from = ip;
        const bool local = (ntohl(peer.sin_addr.s_addr) >> 24) == 127;
        if (!local && std::find(o_.allow.begin(), o_.allow.end(), from) == o_.allow.end()) {
            ::close(fd);
            {
                std::lock_guard<std::mutex> g(m_);
                ++refused_;
            }
            json::Value d = json::Value::object();
            d["from"] = from;
            emit("CALLER_REFUSED", d);
            continue;
        }
        const int one = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        auto l = std::make_shared<Line>();
        l->fd = fd;
        l->from = from;
        l->id = "call-" + std::to_string(++n);
        l->since = std::chrono::steady_clock::now();
        l->vad = EnergyVad(o_.vad);
        bool busy = false;
        std::vector<std::shared_ptr<Line>> ended;
        {
            std::lock_guard<std::mutex> g(m_);
            if (line_) {
                busy = true;
                ++busy_;
            } else {
                line_ = l;
                ++calls_;
                out_8k_.clear();
                down_->reset();
                // Calls that have ended are joined below, outside the lock.
                for (auto it = lines_.begin(); it != lines_.end();) {
                    if ((*it)->done.load()) {
                        ended.push_back(*it);
                        it = lines_.erase(it);
                    } else {
                        ++it;
                    }
                }
                lines_.push_back(l);
                l->thread = std::thread([this, l] { line_loop(l); });
            }
        }
        for (auto& e : ended)
            if (e->thread.joinable())
                e->thread.join();
        if (busy) {
            const auto f = audiosocket::encode(audiosocket::Hangup, nullptr, 0);
            ::send(fd, f.data(), f.size(), MSG_NOSIGNAL);
            ::close(fd);
            json::Value d = json::Value::object();
            d["from"] = from;
            emit("CALLER_BUSY", d);
        }
    }
}

void CallBridge::line_loop(std::shared_ptr<Line> l) {
    audiosocket::Decoder dec;
    std::vector<std::uint8_t> buf(4096);
    std::string ended_by = "caller";
    auto announce = [&] {
        if (l->announced)
            return;
        l->announced = true;
        json::Value d = json::Value::object();
        d["line"] = l->id;
        d["from"] = l->from;
        emit("CALLER_CONNECTED", d);
    };
    bool open = true;
    while (open) {
        if (quit_.load() || l->hang.load()) {
            ended_by = quit_.load() ? "bridge" : "operator";
            const auto f = audiosocket::encode(audiosocket::Hangup, nullptr, 0);
            ::send(l->fd, f.data(), f.size(), MSG_NOSIGNAL);
            break;
        }
        pollfd p{l->fd, POLLIN, 0};
        const int r = ::poll(&p, 1, 10);
        if (r > 0) {
            const ssize_t got = ::recv(l->fd, buf.data(), buf.size(), 0);
            if (got <= 0)
                break;
            const auto at = std::chrono::steady_clock::now();
            dec.push(buf.data(), std::size_t(got));
            while (auto f = dec.next()) {
                if (f->kind == audiosocket::Uuid) {
                    if (!l->announced && f->payload.size() == 16)
                        l->id = audiosocket::uuid_text(f->payload);
                    announce();
                } else if (f->kind == audiosocket::Slin) {
                    announce();
                    const std::size_t n = f->payload.size() / 2;
                    std::vector<std::int16_t> pcm(n);
                    for (std::size_t i = 0; i < n; ++i)
                        pcm[i] = std::int16_t(std::uint16_t(f->payload[i * 2] | (f->payload[i * 2 + 1] << 8)));
                    on_audio(*l, pcm.data(), n, at);
                } else if (f->kind == audiosocket::Dtmf && !f->payload.empty()) {
                    json::Value d = json::Value::object();
                    d["line"] = l->id;
                    d["digit"] = std::string(1, char(f->payload[0]));
                    emit("CALLER_DTMF", d);
                } else if (f->kind == audiosocket::Hangup) {
                    open = false;
                    break;
                } else if (f->kind == audiosocket::Error) {
                    ended_by = "phone system error";
                    open = false;
                    break;
                }
            }
            if (dec.bad()) {
                ended_by = "bridge (bad frame)";
                break;
            }
        } else if (r < 0 && errno != EINTR) {
            break;
        }
        // The mix-minus, 20 ms at a time.
        std::vector<float> send;
        {
            std::lock_guard<std::mutex> g(m_);
            const std::size_t n = out_8k_.size() / 160 * 160;
            send.assign(out_8k_.begin(), out_8k_.begin() + std::ptrdiff_t(n));
            out_8k_.erase(out_8k_.begin(), out_8k_.begin() + std::ptrdiff_t(n));
        }
        for (std::size_t i = 0; i < send.size() && open; i += 160) {
            const auto f = audiosocket::encode_slin(send.data() + i, 160);
            if (::send(l->fd, f.data(), f.size(), MSG_NOSIGNAL) != ssize_t(f.size()))
                open = false;
            else {
                std::lock_guard<std::mutex> g(m_);
                ++frames_out_;
            }
        }
    }
    ::close(l->fd);
    if (l->speaking.load() && !l->speech.empty()) {
        std::lock_guard<std::mutex> g(m_);
        work_.emplace_back(l->id, std::move(l->speech));
        work_cv_.notify_one();
    }
    {
        std::lock_guard<std::mutex> g(m_);
        if (line_ == l)
            line_.reset();
        out_8k_.clear();
    }
    json::Value d = json::Value::object();
    d["line"] = l->id;
    d["seconds"] = std::round(ms_between(l->since, std::chrono::steady_clock::now())) / 1000.0;
    d["ended_by"] = ended_by;
    // Only a caller who hangs up is an incident for the station ledger; a
    // call the operator or the bridge ended is logged as CALL_ENDED.
    emit(ended_by == "caller" ? "CALLER_HANGUP" : "CALL_ENDED", d);
    l->done.store(true);
}

void CallBridge::on_audio(Line& l, const std::int16_t* pcm, std::size_t n,
                          std::chrono::steady_clock::time_point at) {
    {
        std::lock_guard<std::mutex> g(m_);
        ++frames_in_;
    }
    for (std::size_t i = 0; i < n; ++i)
        l.chunk.push_back(float(pcm[i]) / 32768.0f);
    std::size_t used = 0;
    while (l.chunk.size() - used >= 160) {
        const float* c = l.chunk.data() + used;
        used += 160;
        const VadEvent ev = l.vad.push(c, 160);
        l.level.store(l.vad.level_db());
        l.floor.store(l.vad.floor_db());
        if (l.vad.voiced() && !l.was_voiced)
            l.run_at = at;
        l.was_voiced = l.vad.voiced();
        // The barge-in first: the host is cut before anything else happens.
        if (ev == VadEvent::Start && barge_in_.load()) {
            for (const std::string& host : o_.host_channels) {
                const PlayerState ps = audio_.player(host);
                if (!ps.playing)
                    continue;
                if (!audio_.flush(host, o_.fade_ms * std::uint32_t(kRate / 1000)))
                    continue;
                BargeIn b;
                b.line = l.id;
                b.host = host;
                b.caller_db = std::round(l.vad.level_db() * 10) / 10;
                b.state = b.caller_db >= o_.surprised_db ? "listening_surprised" : "listening_annoyed";
                b.clip_at = ps.at;
                b.clip_length = ps.length;
                b.latency_ms = ms_between(l.run_at, std::chrono::steady_clock::now());
                if (h_.barge_in)
                    h_.barge_in(b);
                {
                    std::lock_guard<std::mutex> g(m_);
                    ++barge_ins_;
                    last_barge_ = b;
                }
                json::Value d = json::Value::object();
                d["line"] = b.line;
                d["host"] = b.host;
                d["rig_state"] = b.state;
                d["latency_ms"] = std::round(b.latency_ms * 100) / 100;
                d["caller_db"] = b.caller_db;
                d["cut_at_sample"] = std::int64_t(b.clip_at);
                emit("BARGE_IN", d);
            }
        }
        l.speaking.store(l.vad.speaking());
        // What the caller says, for the transcriber.
        std::vector<float> s16;
        l.up16.process(c, 160, s16);
        if (ev == VadEvent::Start) {
            l.speech.clear();
            for (const auto& p : l.preroll)
                l.speech.insert(l.speech.end(), p.begin(), p.end());
        }
        if (l.vad.speaking() || ev == VadEvent::End)
            l.speech.insert(l.speech.end(), s16.begin(), s16.end());
        l.preroll.push_back(s16);
        while (l.preroll.size() > std::size_t(o_.vad.onset_chunks + 3))
            l.preroll.pop_front();
        const bool too_long = double(l.speech.size()) >= o_.max_utterance_seconds * 16000;
        if ((ev == VadEvent::End || (too_long && l.vad.speaking())) && l.speech.size() >= 3200) {
            std::lock_guard<std::mutex> g(m_);
            work_.emplace_back(l.id, std::move(l.speech));
            l.speech.clear();
            work_cv_.notify_one();
        }
        // Then onto the air.
        std::vector<float> s48;
        l.up48.process(c, 160, s48);
        audio_.feed(o_.caller_channel, s48.data(), s48.size());
    }
    l.chunk.erase(l.chunk.begin(), l.chunk.begin() + std::ptrdiff_t(used));
}

void CallBridge::worker_loop() {
    for (;;) {
        std::pair<std::string, std::vector<float>> job;
        {
            std::unique_lock<std::mutex> g(m_);
            work_cv_.wait(g, [this] { return quit_.load() || !work_.empty(); });
            if (work_.empty())
                return;
            job = std::move(work_.front());
            work_.pop_front();
        }
        std::string text;
        if (h_.transcribe)
            text = h_.transcribe(job.second);
        json::Value d = json::Value::object();
        d["line"] = job.first;
        d["seconds"] = std::round(double(job.second.size()) / 16.0) / 1000.0;
        d["text"] = text;
        {
            std::lock_guard<std::mutex> g(m_);
            said_.push_back(d);
            while (said_.size() > 100)
                said_.pop_front();
        }
        emit("CALLER_UTTERANCE", d);
    }
}

bool CallBridge::hangup(std::string* error) {
    std::lock_guard<std::mutex> g(m_);
    if (!line_)
        return fail(error, "no call is on the air");
    line_->hang.store(true);
    return true;
}

std::vector<json::Value> CallBridge::take_utterances() {
    std::lock_guard<std::mutex> g(m_);
    std::vector<json::Value> v(said_.begin(), said_.end());
    said_.clear();
    return v;
}

json::Value CallBridge::status() const {
    std::lock_guard<std::mutex> g(m_);
    json::Value o = json::Value::object();
    o["running"] = running_.load();
    o["port"] = port_;
    o["barge_in"] = barge_in_.load();
    o["transcriber"] = bool(h_.transcribe);
    if (line_) {
        json::Value a = json::Value::object();
        a["line"] = line_->id;
        a["seconds"] = std::round(ms_between(line_->since, std::chrono::steady_clock::now())) / 1000.0;
        a["speaking"] = line_->speaking.load();
        a["level_db"] = std::round(line_->level.load() * 10) / 10;
        a["noise_db"] = std::round(line_->floor.load() * 10) / 10;
        o["on_air"] = std::move(a);
    } else {
        o["on_air"] = nullptr;
    }
    o["calls"] = std::int64_t(calls_);
    o["busy"] = std::int64_t(busy_);
    o["refused"] = std::int64_t(refused_);
    o["barge_ins"] = std::int64_t(barge_ins_);
    o["frames_in"] = std::int64_t(frames_in_);
    o["frames_out"] = std::int64_t(frames_out_);
    if (last_barge_) {
        json::Value b = json::Value::object();
        b["line"] = last_barge_->line;
        b["host"] = last_barge_->host;
        b["rig_state"] = last_barge_->state;
        b["latency_ms"] = std::round(last_barge_->latency_ms * 100) / 100;
        o["last_barge_in"] = std::move(b);
    }
    return o;
}

} // namespace playplay::show
