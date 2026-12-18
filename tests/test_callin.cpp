// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The call-in bridge (No Humans TV phase 4): the voice detector, the
// resamplers, the AudioSocket frames, a host cut off mid-word with the fade,
// the caller on the air but not in their own mix-minus, the listening rig
// looks, and acceptance test 4: a test client on a real socket talks over
// the host and the host is cut, and the rig switched, in under 200 ms.
#include "check.hpp"
#include "loopback.hpp"
#include "playplay/show/callin.hpp"
#include "playplay/show/scene.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

using namespace playplay;
using namespace playplay::show;
using Clock = std::chrono::steady_clock;

namespace {

constexpr double kPi = 3.14159265358979323846;

double rms_db(const float* s, std::size_t n) {
    double sum = 0;
    for (std::size_t i = 0; i < n; ++i)
        sum += double(s[i]) * s[i];
    return n ? 20 * std::log10(std::sqrt(sum / double(n)) + 1e-12) : -240;
}

std::vector<float> sine(int rate, double hz, double amp, std::size_t n) {
    std::vector<float> v(n);
    for (std::size_t i = 0; i < n; ++i)
        v[i] = float(amp * std::sin(2 * kPi * hz * double(i) / rate));
    return v;
}

/// Something like a voice: a 140 Hz buzz with its harmonics shaped like a
/// vowel, at the sample offset `from` (so chunks join up).
std::vector<float> voice(int rate, double amp, std::size_t n, std::size_t from = 0) {
    std::vector<float> v(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double t = double(i + from) / rate;
        double s = 0;
        for (int h = 1; h <= 20; ++h) {
            const double f = 140.0 * h;
            if (f > rate / 2.2)
                break;
            const double formant = std::exp(-std::pow((f - 700) / 400, 2)) + 0.6 * std::exp(-std::pow((f - 1200) / 500, 2)) + 0.15;
            s += formant * std::sin(2 * kPi * f * t) / h;
        }
        v[i] = float(amp * s);
    }
    return v;
}

std::uint32_t g_seed = 12345;
std::vector<float> hiss(std::size_t n, double amp) {
    std::vector<float> v(n);
    for (auto& x : v) {
        g_seed = g_seed * 1664525u + 1013904223u;
        x = float(amp * (double(g_seed >> 8) / double(1u << 24) * 2 - 1));
    }
    return v;
}

int zero_crossings(const std::vector<float>& v, std::size_t from) {
    int n = 0;
    for (std::size_t i = from + 1; i < v.size(); ++i)
        if ((v[i - 1] < 0) != (v[i] < 0))
            ++n;
    return n;
}

bool send_all(int fd, const std::vector<std::uint8_t>& b) {
    return ::send(fd, b.data(), b.size(), MSG_NOSIGNAL) == ssize_t(b.size());
}

int connect_to(int port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(std::uint16_t(port));
    ::inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

/// The test's phone: reads what the bridge sends back on its own thread.
struct Phone {
    int fd = -1;
    std::mutex m;
    std::vector<std::pair<Clock::time_point, audiosocket::Frame>> got;
    std::atomic<bool> quit{false};
    std::thread t;
    explicit Phone(int sock) : fd(sock) {
        t = std::thread([this] {
            audiosocket::Decoder d;
            std::vector<std::uint8_t> buf(4096);
            while (!quit.load()) {
                pollfd p{fd, POLLIN, 0};
                if (::poll(&p, 1, 10) <= 0)
                    continue;
                const ssize_t n = ::recv(fd, buf.data(), buf.size(), 0);
                if (n <= 0)
                    break;
                d.push(buf.data(), std::size_t(n));
                while (auto f = d.next()) {
                    std::lock_guard<std::mutex> g(m);
                    got.emplace_back(Clock::now(), std::move(*f));
                }
            }
        });
    }
    ~Phone() {
        quit.store(true);
        if (t.joinable())
            t.join();
        if (fd >= 0)
            ::close(fd);
    }
    /// The sound received between two times, as floats.
    std::vector<float> heard(Clock::time_point a, Clock::time_point b) {
        std::lock_guard<std::mutex> g(m);
        std::vector<float> v;
        for (const auto& [at, f] : got) {
            if (f.kind != audiosocket::Slin || at < a || at > b)
                continue;
            for (std::size_t i = 0; i + 1 < f.payload.size(); i += 2)
                v.push_back(float(std::int16_t(std::uint16_t(f.payload[i] | (f.payload[i + 1] << 8)))) / 32768.0f);
        }
        return v;
    }
    bool hung_up() {
        std::lock_guard<std::mutex> g(m);
        for (const auto& e : got)
            if (e.second.kind == audiosocket::Hangup)
                return true;
        return false;
    }
};

std::shared_ptr<WavClip> clip_of(const std::vector<float>& mono) {
    auto c = std::make_shared<WavClip>();
    c->rate = kRate;
    c->channels = 1;
    c->samples = mono;
    return c;
}

} // namespace

int main() {
    // ---- resampling ----
    {
        Resampler up(8000, kRate), down(kRate, 8000), bad(8000, 44100);
        CHECK(up.ok() && down.ok() && !bad.ok());
        const auto s8 = sine(8000, 440, 0.5, 8000);
        std::vector<float> s48;
        for (std::size_t i = 0; i < s8.size(); i += 160) // in 20 ms pieces, as the bridge does
            up.process(s8.data() + i, 160, s48);
        CHECK_EQ(s48.size(), 48000u);
        CHECK(std::fabs(rms_db(s48.data() + 4800, 43200) - rms_db(s8.data(), s8.size())) < 0.3);
        CHECK(std::abs(zero_crossings(s48, 4800) - 2 * 440 * 43200 / 48000) <= 2);
        const auto keep = sine(kRate, 2000, 0.5, 48000), drop = sine(kRate, 6000, 0.5, 48000);
        std::vector<float> k8, d8;
        down.process(keep.data(), keep.size(), k8);
        down.reset();
        down.process(drop.data(), drop.size(), d8);
        CHECK_EQ(k8.size(), 8000u);
        CHECK(std::fabs(rms_db(k8.data() + 800, 7200) - rms_db(keep.data(), keep.size())) < 0.5);
        CHECK(rms_db(d8.data() + 800, 7200) < rms_db(drop.data(), drop.size()) - 30); // above 4 kHz is gone
    }

    // ---- AudioSocket frames ----
    {
        const std::uint8_t id[16] = {0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc, 0xde, 0xf0,
                                     0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef};
        std::vector<std::uint8_t> stream = audiosocket::encode(audiosocket::Uuid, id, 16);
        const float half[3] = {0.5f, -1.5f, 0.0f};
        const auto a = audiosocket::encode_slin(half, 3);
        stream.insert(stream.end(), a.begin(), a.end());
        const std::uint8_t digit = '7';
        const auto d = audiosocket::encode(audiosocket::Dtmf, &digit, 1);
        stream.insert(stream.end(), d.begin(), d.end());
        audiosocket::Decoder dec;
        std::vector<audiosocket::Frame> frames;
        for (std::uint8_t b : stream) { // one byte at a time
            dec.push(&b, 1);
            while (auto f = dec.next())
                frames.push_back(*f);
        }
        CHECK_EQ(frames.size(), 3u);
        CHECK(audiosocket::uuid_text(frames[0].payload) == "12345678-9abc-def0-0123-456789abcdef");
        CHECK(frames[1].kind == audiosocket::Slin && frames[1].payload.size() == 6);
        CHECK_EQ(std::int16_t(std::uint16_t(frames[1].payload[0] | (frames[1].payload[1] << 8))), 16384);
        CHECK_EQ(std::int16_t(std::uint16_t(frames[1].payload[2] | (frames[1].payload[3] << 8))), -32767); // clipped
        CHECK(frames[2].kind == audiosocket::Dtmf && frames[2].payload[0] == '7');
        audiosocket::Decoder huge;
        const std::uint8_t big[3] = {0x10, 0xff, 0xff};
        huge.push(big, 3);
        CHECK(!huge.next() && huge.bad());
    }

    // ---- the voice detector ----
    {
        EnergyVad v;
        int starts = 0;
        for (int i = 0; i < 50; ++i) { // a second of line noise
            const auto n = hiss(160, 0.002);
            starts += v.push(n.data(), 160) == VadEvent::Start;
        }
        CHECK_EQ(starts, 0);
        CHECK(v.floor_db() < -55);
        const auto loud_hiss = hiss(160, 0.3); // loud, but hiss crosses zero too often
        CHECK(v.push(loud_hiss.data(), 160) == VadEvent::None && !v.voiced());
        const auto talk = voice(8000, 0.1, 160 * 40);
        CHECK(v.push(talk.data(), 160) == VadEvent::None && v.voiced());
        CHECK(v.push(talk.data() + 160, 160) == VadEvent::Start); // the second voiced chunk: 40 ms
        CHECK(v.speaking());
        for (int i = 2; i < 40; ++i)
            CHECK(v.push(talk.data() + 160 * i, 160) == VadEvent::None);
        const auto quiet = hiss(160, 0.002);
        int at = -1;
        for (int i = 0; i < 20 && at < 0; ++i)
            if (v.push(quiet.data(), 160) == VadEvent::End)
                at = i;
        CHECK_EQ(at, 14); // 300 ms of quiet
        CHECK(!v.speaking());
    }

    // ---- flush and feed on the show's audio ----
    {
        ShowAudio a;
        CHECK(a.play("gary", clip_of(sine(kRate, 300, 0.5, kRate)), "tts", false));
        a.step(4800);
        CHECK(a.flush("gary", 240));
        CHECK(!a.flush("radio", 240)); // nothing playing there
        std::vector<float> tx, mm;
        int tap = a.add_tap([&](const BusMatrix& m) {
            const float* t = m.bus(Bus::TxMain);
            const float* x = m.bus(Bus::CallerMixMinus);
            for (std::size_t i = 0; i < m.frames(); ++i) {
                tx.push_back(t[i * 2]);
                mm.push_back(x[i * 2]);
            }
        });
        a.step(480);
        CHECK(!a.player("gary").playing);
        CHECK_EQ(a.player("gary").at, 4800u + 240u); // the fade ran, then it stopped
        CHECK(std::fabs(tx[0]) > 0.0f || std::fabs(tx[1]) > 0.0f);
        CHECK(std::fabs(tx[239]) < 0.01f);
        CHECK(rms_db(tx.data() + 240, 240) < -200);
        tx.clear();
        mm.clear();
        const auto c = sine(kRate, 500, 0.25, 960);
        CHECK(a.feed("caller", c.data(), c.size()));
        CHECK(!a.feed("nobody", c.data(), c.size()));
        a.step(960);
        CHECK(std::fabs(rms_db(tx.data(), 960) - rms_db(c.data(), 960)) < 0.1); // on the air
        CHECK(rms_db(mm.data(), 960) < -200);                                  // not in their own ear
        a.remove_tap(tap);
        std::vector<float> lots(kRate * 3, 0.1f);
        a.feed("caller", lots.data(), lots.size());
        CHECK_EQ(a.feed_dropped(), std::uint64_t(kRate)); // two seconds wait at most
    }

    // ---- the listening looks ----
    {
        CHECK(rig_state_from_name("listening_annoyed") == RigState::ListeningAnnoyed);
        CHECK(!rig_state_from_name("asleep"));
        auto j = json::parse(R"({"width":320,"height":180,"frames":60,"rigs":[{"name":"gary","stem":"gary",
            "states":[{"frame":30,"state":"listening_surprised"},{"frame":10,"state":"listening_annoyed"}]}]})");
        CHECK(j.has_value());
        std::string err;
        auto sc = scene_from_json(*j, ".", &err);
        CHECK(sc.has_value());
        if (sc) {
            const Rig& r = sc->rigs[0];
            CHECK(r.state_at(0) == RigState::Talking && r.state_at(10) == RigState::ListeningAnnoyed &&
                  r.state_at(29) == RigState::ListeningAnnoyed && r.state_at(59) == RigState::ListeningSurprised);
            CHECK(scene_to_json(*sc)["rigs"].items()[0]["states"].items().size() == 2);
            // A voice that never stops: talking opens the mouth, listening holds it at rest.
            std::map<std::string, std::shared_ptr<const WavClip>> stems{{"gary", clip_of(voice(kRate, 0.4, kRate))}};
            Compositor c(*sc, stems);
            CHECK(c.mouth_box(0, 5)[3] > c.mouth_box(0, 20)[3]);
            gfx::Image annoyed, surprised;
            c.render(20, annoyed);
            c.render(40, surprised);
            CHECK(annoyed.px.size() == surprised.px.size() && annoyed.px != surprised.px); // the brows and eyes
            // While listening the mouth doesn't follow the voice: it matches the same scene with no voice.
            Compositor quiet(*sc, {});
            CHECK(std::fabs(c.mouth_box(0, 20)[3] - quiet.mouth_box(0, 20)[3]) < 0.5);
            CHECK(std::fabs(c.mouth_box(0, 40)[3] - quiet.mouth_box(0, 40)[3]) < 0.5);
        }
        auto bad = json::parse(R"({"rigs":[{"name":"gary","states":[{"frame":1,"state":"asleep"}]}]})");
        CHECK(!scene_from_json(*bad, ".", &err) && err.find("asleep") != std::string::npos);
    }

    // ---- acceptance test 4: a caller talks over the host ----
    if (!playplay::check::loopback_ok()) {
        std::puts("skip: loopback is down here, so acceptance test 4 (a real socket) did not run");
    } else {
        ShowAudio audio;
        // The host's speech (a long synthetic "TTS" line) is going out.
        CHECK(audio.play("gary", clip_of(voice(kRate, 0.15, std::size_t(kRate) * 10)), "tts-line", false));
        std::mutex em;
        std::vector<std::pair<std::string, json::Value>> events;
        std::atomic<bool> barged{false};
        Clock::time_point barge_at;
        BargeIn seen;
        CallBridgeHooks hooks;
        hooks.event = [&](const std::string& type, const json::Value& d) {
            std::lock_guard<std::mutex> g(em);
            events.emplace_back(type, d);
        };
        hooks.barge_in = [&](const BargeIn& b) {
            std::lock_guard<std::mutex> g(em);
            barge_at = Clock::now();
            seen = b;
            barged.store(true);
        };
        hooks.transcribe = [](const std::vector<float>& pcm) {
            return "a caller, " + std::to_string(pcm.size() / 1600) + " tenths of a second";
        };
        CallBridgeOptions opt;
        CallBridge bridge(audio, opt, hooks);
        std::string err;
        CHECK(bridge.start(&err));
        CHECK(bridge.port() > 0);
        CHECK(audio.start_live(&err));
        auto count = [&](const std::string& type) {
            std::lock_guard<std::mutex> g(em);
            int n = 0;
            for (const auto& e : events)
                n += e.first == type;
            return n;
        };
        auto wait_for = [&](auto pred, int ms) {
            for (int i = 0; i < ms && !pred(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return pred();
        };

        const int fd = connect_to(bridge.port());
        CHECK(fd >= 0);
        Phone phone(fd);
        const std::uint8_t id[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        CHECK(send_all(fd, audiosocket::encode(audiosocket::Uuid, id, 16)));
        // Half a second of the caller's quiet line, sent in real time.
        const Clock::time_point call_start = Clock::now();
        for (int i = 0; i < 25; ++i) {
            const auto n = hiss(160, 0.002);
            CHECK(send_all(fd, audiosocket::encode_slin(n.data(), 160)));
            std::this_thread::sleep_until(call_start + std::chrono::milliseconds(20 * (i + 1)));
        }
        CHECK(wait_for([&] { return count("CALLER_CONNECTED") == 1; }, 500));
        const Clock::time_point before = Clock::now();
        CHECK(audio.player("gary").playing);
        // A second caller while the line is busy is turned away.
        {
            const int fd2 = connect_to(bridge.port());
            CHECK(fd2 >= 0);
            Phone second(fd2);
            CHECK(wait_for([&] { return second.hung_up(); }, 1000));
            CHECK(wait_for([&] { return count("CALLER_BUSY") == 1; }, 500));
        }
        // The caller starts talking, mid-word for the host.
        const Clock::time_point t0 = Clock::now();
        const auto talk = voice(8000, 0.08, 160 * 50);
        for (int i = 0; i < 50; ++i) {
            CHECK(send_all(fd, audiosocket::encode_slin(talk.data() + 160 * i, 160)));
            std::this_thread::sleep_until(t0 + std::chrono::milliseconds(20 * (i + 1)));
        }
        CHECK(barged.load());
        double took = 0;
        {
            std::lock_guard<std::mutex> g(em);
            took = std::chrono::duration<double, std::milli>(barge_at - t0).count();
            CHECK(seen.host == "gary");
            CHECK(seen.state == "listening_annoyed");
            CHECK(seen.latency_ms >= 0 && seen.latency_ms < 200);
            CHECK(seen.clip_at > std::uint64_t(kRate) / 2 && seen.clip_at < seen.clip_length); // mid-line
            CHECK(seen.line == "01020304-0506-0708-090a-0b0c0d0e0f10");
        }
        std::printf("barge-in: cut %.1f ms after the caller's first word was sent (bridge: %.2f ms)\n", took,
                    seen.latency_ms);
        CHECK(took < 200);
        CHECK(!audio.player("gary").playing);
        CHECK_EQ(count("BARGE_IN"), 1);
        // The caller heard the host before, and hears neither the host (cut)
        // nor their own voice (the mix-minus) while they talk.
        const auto heard_before = phone.heard(call_start + std::chrono::milliseconds(150), before);
        const auto heard_during = phone.heard(t0 + std::chrono::milliseconds(300), t0 + std::chrono::milliseconds(950));
        CHECK(heard_before.size() > 1600);
        CHECK(heard_during.size() > 1600);
        CHECK(rms_db(heard_before.data(), heard_before.size()) > -30);
        CHECK(rms_db(heard_during.data(), heard_during.size()) < -60);
        // Quiet again: what they said goes to the transcriber.
        const Clock::time_point t1 = Clock::now();
        for (int i = 0; i < 25; ++i) {
            const auto n = hiss(160, 0.002);
            CHECK(send_all(fd, audiosocket::encode_slin(n.data(), 160)));
            std::this_thread::sleep_until(t1 + std::chrono::milliseconds(20 * (i + 1)));
        }
        CHECK(wait_for([&] { return count("CALLER_UTTERANCE") == 1; }, 2000));
        const auto said = bridge.take_utterances();
        CHECK_EQ(said.size(), 1u);
        if (!said.empty()) {
            CHECK(said[0]["seconds"].as_number() > 0.9 && said[0]["seconds"].as_number() < 1.5);
            CHECK(said[0]["text"].str().find("a caller") == 0);
        }
        const json::Value st = bridge.status();
        CHECK(st["on_air"]["line"].str() == "01020304-0506-0708-090a-0b0c0d0e0f10");
        CHECK(st["barge_ins"].as_int() == 1 && st["busy"].as_int() == 1 && st["frames_out"].as_int() > 50);
        // The operator hangs up.
        CHECK(bridge.hangup(&err));
        CHECK(wait_for([&] { return phone.hung_up(); }, 1000));
        CHECK(wait_for([&] { return count("CALL_ENDED") == 1; }, 1000));
        CHECK(count("CALLER_HANGUP") == 0);
        {
            std::lock_guard<std::mutex> g(em);
            for (const auto& e : events)
                if (e.first == "CALL_ENDED")
                    CHECK(e.second["ended_by"].str() == "operator");
        }
        CHECK(!bridge.hangup(&err));
        // A loud caller surprises the host instead, and a caller who hangs up
        // themself is logged as that.
        CHECK(audio.play("vixen", clip_of(voice(kRate, 0.15, std::size_t(kRate) * 10)), "tts-line", false));
        const int fd3 = connect_to(bridge.port());
        CHECK(fd3 >= 0);
        {
            Phone third(fd3);
            barged.store(false);
            const Clock::time_point t2 = Clock::now();
            for (int i = 0; i < 10; ++i) {
                const auto n = hiss(160, 0.002);
                send_all(fd3, audiosocket::encode_slin(n.data(), 160));
                std::this_thread::sleep_until(t2 + std::chrono::milliseconds(20 * (i + 1)));
            }
            const auto shout = voice(8000, 0.6, 160 * 10);
            for (int i = 0; i < 10; ++i) {
                send_all(fd3, audiosocket::encode_slin(shout.data() + 160 * i, 160));
                std::this_thread::sleep_until(t2 + std::chrono::milliseconds(200 + 20 * (i + 1)));
            }
            CHECK(wait_for([&] { return barged.load(); }, 500));
            {
                std::lock_guard<std::mutex> g(em);
                CHECK(seen.host == "vixen" && seen.state == "listening_surprised");
            }
            CHECK(send_all(fd3, audiosocket::encode(audiosocket::Hangup, nullptr, 0)));
            CHECK(wait_for([&] { return count("CALLER_HANGUP") == 1; }, 1000));
        }
        {
            std::lock_guard<std::mutex> g(em);
            std::string last;
            for (const auto& e : events)
                if (e.first == "CALLER_HANGUP")
                    last = e.second["ended_by"].str();
            CHECK(last == "caller");
        }
        audio.stop_live();
        bridge.stop();
        CHECK(!bridge.running());
    }

    // ---- only the box itself (and addresses it is told) may hand over calls ----
    {
        ShowAudio audio;
        CallBridgeOptions o;
        o.listen = "127.0.0.1";
        CallBridge b(audio, o);
        std::string err;
        CHECK(!b.start(&err) && err.find("host:port") != std::string::npos);
        CallBridgeOptions o2;
        o2.listen = "localhost:0";
        CallBridge b2(audio, o2);
        CHECK(!b2.start(&err) && err.find("IPv4") != std::string::npos);
    }
    CHECK_DONE();
}
