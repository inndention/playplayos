// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// No Humans TV phase 1, acceptance test 1 (docs/nhtv.md): two test WAVs play
// into BUS_TX_MAIN and BUS_RADIO_DOWNTHEDIAL, the radio's cross-bleed is
// faded up, and the ISO stems come out clean, sample-aligned, the same on
// every run, and with no xruns. Also the bus matrix, the mix-minus, the WAV
// reader and writer, and the frame clock.
#include "check.hpp"
#include "playplay/show/buses.hpp"
#include "playplay/show/show_audio.hpp"
#include "playplay/show/wav.hpp"

#include <unistd.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace playplay::show;
namespace fs = std::filesystem;

namespace {

std::string temp_dir() {
    char tmpl[] = "/tmp/pp-buses-XXXXXX";
    const char* d = ::mkdtemp(tmpl);
    return d ? d : "";
}

void put(std::vector<unsigned char>& v, std::uint32_t x, int bytes) {
    for (int i = 0; i < bytes; ++i)
        v.push_back(static_cast<unsigned char>(x >> (8 * i)));
}

// A plain PCM WAV written by hand, so the reader is checked against
// something it didn't write.
void write_pcm(const std::string& path, int rate, int channels, int bits, const std::vector<std::int32_t>& s) {
    const std::uint32_t data = std::uint32_t(s.size()) * std::uint32_t(bits / 8);
    std::vector<unsigned char> v;
    v.insert(v.end(), {'R', 'I', 'F', 'F'});
    put(v, 36 + data, 4);
    v.insert(v.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    put(v, 16, 4);
    put(v, 1, 2);
    put(v, std::uint32_t(channels), 2);
    put(v, std::uint32_t(rate), 4);
    put(v, std::uint32_t(rate * channels * bits / 8), 4);
    put(v, std::uint32_t(channels * bits / 8), 2);
    put(v, std::uint32_t(bits), 2);
    v.insert(v.end(), {'d', 'a', 't', 'a'});
    put(v, data, 4);
    for (std::int32_t x : s)
        put(v, std::uint32_t(x), bits / 8);
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(v.data()), std::streamsize(v.size()));
}

std::vector<std::int32_t> tone(int frames, int channels, double hz, double level, int bits) {
    std::vector<std::int32_t> s;
    const double full = double((1 << (bits - 1)) - 1);
    for (int f = 0; f < frames; ++f)
        for (int c = 0; c < channels; ++c)
            s.push_back(std::int32_t(std::lround(std::sin(2.0 * M_PI * hz * f / kRate + c) * level * full)));
    return s;
}

std::vector<unsigned char> slurp(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

std::uint64_t bext_time_ref(const std::vector<unsigned char>& d) {
    for (std::size_t at = 12; at + 8 <= d.size();) {
        const std::uint32_t len = std::uint32_t(d[at + 4]) | std::uint32_t(d[at + 5]) << 8 |
                                  std::uint32_t(d[at + 6]) << 16 | std::uint32_t(d[at + 7]) << 24;
        if (std::memcmp(d.data() + at, "bext", 4) == 0) {
            const unsigned char* t = d.data() + at + 8 + 338;
            std::uint64_t v = 0;
            for (int i = 7; i >= 0; --i)
                v = v << 8 | t[i];
            return v;
        }
        at += 8 + len + (len & 1);
    }
    return ~0ull;
}

struct Capture {
    std::vector<float> tx, mm, ifb, radio;
};

// The acceptance run: hosts and a caller on the program, the radio on its
// own bus, then the radio's bleed into the program faded up.
Capture run_show(const std::string& archive, const std::string& gary_wav, const std::string& radio_wav,
                 const std::string& caller_wav, std::vector<StemFile>* stems, std::uint64_t* xruns) {
    ShowAudio a;
    Capture cap;
    a.set_tap([&](const BusMatrix& m) {
        const std::size_t n = m.frames() * 2;
        cap.tx.insert(cap.tx.end(), m.bus(Bus::TxMain), m.bus(Bus::TxMain) + n);
        cap.mm.insert(cap.mm.end(), m.bus(Bus::CallerMixMinus), m.bus(Bus::CallerMixMinus) + n);
        cap.ifb.insert(cap.ifb.end(), m.bus(Bus::TalkbackIfb), m.bus(Bus::TalkbackIfb) + n);
        cap.radio.insert(cap.radio.end(), m.bus(Bus::RadioDownTheDial), m.bus(Bus::RadioDownTheDial) + n);
    });
    std::string err;
    CHECK(a.play_file("gary", gary_wav, false, &err));
    CHECK(a.play_file("RADIO", radio_wav, true, &err));
    CHECK(a.play_file("caller", caller_wav, false, &err));
    CHECK(a.set_gain_db("caller", -6.0, 0, &err));
    CHECK(a.start_recording(archive, "2026-12-16", 123456, true, &err));
    a.step(24000);           // half a second, radio kept off the program
    a.set_bleed_db(-6.0, 100); // the cross-bleed: up to -6 dB over 100 ms
    a.step(72000);
    CHECK(a.stop_recording(&err));
    if (stems)
        *stems = a.stems();
    if (xruns)
        *xruns = a.xruns();
    return cap;
}

} // namespace

int main() {
    // Names and the dB helpers.
    CHECK(bus_from_name("BUS_TX_MAIN") == Bus::TxMain);
    CHECK(bus_from_name("bus_caller_mixminus") == Bus::CallerMixMinus);
    CHECK(bus_from_name("ifb") == Bus::TalkbackIfb);
    CHECK(bus_from_name("Radio") == Bus::RadioDownTheDial);
    CHECK(!bus_from_name("BUS_NOPE"));
    CHECK(std::string(bus_name(Bus::RadioDownTheDial)) == "BUS_RADIO_DOWNTHEDIAL");
    CHECK(db_to_gain(-200) == 0.0f);
    CHECK(std::fabs(db_to_gain(-6.0) - 0.501187f) < 1e-5f);
    CHECK(std::fabs(gain_to_db(db_to_gain(-12.0)) + 12.0) < 1e-4);

    // A ramp moves in a straight line and lands exactly.
    {
        Ramp r(0.0f);
        r.set(1.0f, 4);
        CHECK(r.next() == 0.0f);
        CHECK(r.next() == 0.25f);
        CHECK(r.next() == 0.5f);
        CHECK(r.next() == 0.75f);
        CHECK(!r.moving());
        CHECK(r.next() == 1.0f);
        r.set(0.0f, 0);
        CHECK(r.next() == 0.0f);
    }

    // The matrix: talkback stays off the program, the mix-minus is the
    // program without the caller, and overs are counted.
    {
        BusMatrix m;
        const int host = m.add_channel("host", Bus::TxMain);
        const int caller = m.add_channel("caller", Bus::TxMain, true);
        const int crew = m.add_channel("crew", Bus::TalkbackIfb);
        const int radio = m.add_channel("radio", Bus::RadioDownTheDial);
        CHECK(m.find("CALLER") == caller);
        CHECK(m.find("nobody") == -1);
        std::vector<float> h(8, 0.25f), c(8, 0.5f), k(8, 0.125f), r(8, 0.75f);
        m.mix({h.data(), c.data(), k.data(), r.data()}, 4);
        for (int i = 0; i < 8; ++i) {
            CHECK(m.bus(Bus::TxMain)[i] == 0.75f);
            CHECK(m.bus(Bus::CallerMixMinus)[i] == 0.25f);
            CHECK(m.bus(Bus::TalkbackIfb)[i] == 0.125f);
            CHECK(m.bus(Bus::RadioDownTheDial)[i] == 0.75f);
        }
        m.set_bleed(1.0f, 0);
        m.set_gain(host, 2.0f, 0);
        m.mix({h.data(), c.data(), nullptr, r.data()}, 4);
        CHECK(m.bus(Bus::TxMain)[0] == 1.75f);
        CHECK(m.bus(Bus::CallerMixMinus)[0] == 1.25f);
        CHECK(m.bus(Bus::TalkbackIfb)[0] == 0.0f);
        const BusMeter tm = m.take_meter(Bus::TxMain);
        CHECK(tm.peak == 1.75f);
        CHECK_EQ(tm.overs, 8u);
        CHECK(m.take_meter(Bus::TxMain).overs == 0u);
        CHECK(m.take_channel_peak(host) == 0.5f);
        CHECK(m.take_channel_peak(crew) == 0.125f);
        (void)radio;
    }

    // The frame clock: whole samples from the frame number alone.
    CHECK_EQ(ShowAudio::samples_at_frame(60, 60, 1), 48000u);
    CHECK_EQ(ShowAudio::samples_at_frame(30, 30000, 1001), 48048u);
    CHECK_EQ(ShowAudio::samples_at_frame(1, 24, 1), 2000u);
    CHECK_EQ(ShowAudio::samples_at_frame(5, 0, 1), 0u);

    const std::string dir = temp_dir();
    CHECK(!dir.empty());
    const std::string gary_wav = dir + "/gary.wav", radio_wav = dir + "/radio.wav", caller_wav = dir + "/caller.wav";
    write_pcm(gary_wav, kRate, 1, 16, tone(48000, 1, 440, 0.4, 16));   // 1 s, mono, 16-bit
    write_pcm(radio_wav, kRate, 2, 24, tone(12000, 2, 1000, 0.5, 24)); // 0.25 s, stereo, 24-bit, looped
    write_pcm(caller_wav, kRate, 1, 16, tone(96000, 1, 300, 0.3, 16));

    // The reader.
    {
        std::string err;
        auto g = read_wav(gary_wav, &err);
        CHECK(g.has_value());
        CHECK_EQ(g->rate, 48000);
        CHECK_EQ(g->channels, 1);
        CHECK_EQ(g->frames(), 48000u);
        auto r = read_wav(radio_wav, &err);
        CHECK(r && r->channels == 2 && r->frames() == 12000u);
        CHECK(!read_wav(dir + "/missing.wav", &err));
        std::ofstream(dir + "/junk.wav") << "not a wav";
        CHECK(!read_wav(dir + "/junk.wav", &err));
        CHECK(err.find("isn't a WAV") != std::string::npos);
        write_pcm(dir + "/cd.wav", 44100, 2, 16, tone(441, 2, 440, 0.1, 16));
        ShowAudio a;
        CHECK(!a.play_file("gary", dir + "/cd.wav", false, &err));
        CHECK(err.find("48000") != std::string::npos);
        CHECK(!a.play_file("nobody", gary_wav, false, &err));
        CHECK(err.find("no channel") != std::string::npos);
        CHECK(!a.start_recording(dir, "16/12/2026", 0, false, &err));
        CHECK(!a.stop_recording(&err));
    }

    // Acceptance test 1.
    const std::string archive = dir + "/archive";
    std::vector<StemFile> stems;
    std::uint64_t xruns = 99;
    const Capture cap = run_show(archive, gary_wav, radio_wav, caller_wav, &stems, &xruns);
    CHECK_EQ(xruns, 0u);
    CHECK_EQ(stems.size(), 9u); // 5 ISO + 4 buses
    const std::string sd = archive + "/2026-12-16/stems/";
    for (const char* n : {"gary_iso", "vixen_iso", "caller_iso", "talkback_iso", "radio_iso", "bus_tx_main",
                          "bus_caller_mixminus", "bus_talkback_ifb", "bus_radio_downthedial"})
        CHECK(fs::exists(sd + n + ".wav"));
    for (const auto& s : stems)
        CHECK_EQ(s.frames, 96000u);
    {
        const auto d = slurp(sd + "gary_iso.wav");
        CHECK(d.size() > 96000u * 6u);
        CHECK(std::memcmp(d.data(), "RIFF", 4) == 0);
        CHECK_EQ(bext_time_ref(d), 123456u);
        std::string err;
        auto iso = read_wav(sd + "gary_iso.wav", &err);
        auto src = read_wav(gary_wav, &err);
        CHECK(iso && src && iso->rate == 48000 && iso->channels == 2 && iso->frames() == 96000u);
        // 16-bit source samples come back exactly through 24 bits; the clip
        // ends at 1 s and the stem carries on in silence, on the same sample.
        bool same = true;
        for (std::size_t f = 0; f < 96000 && iso && src; ++f) {
            const float want = f < 48000 ? src->samples[f] : 0.0f;
            same = same && iso->samples[f * 2] == want && iso->samples[f * 2 + 1] == want;
        }
        CHECK(same);
        auto vixen = read_wav(sd + "vixen_iso.wav", &err);
        bool silent = true;
        for (float v : vixen ? vixen->samples : std::vector<float>{1.0f})
            silent = silent && v == 0.0f;
        CHECK(silent);
    }
    // The program: no radio until the bleed, then a straight 100 ms fade up
    // to -6 dB of it; the mix-minus is the program without the caller.
    {
        CHECK_EQ(cap.tx.size(), 96000u * 2u);
        const float g6 = db_to_gain(-6.0);
        const float caller_gain = db_to_gain(-6.0);
        std::string err;
        auto gary = read_wav(gary_wav, &err);
        auto caller = read_wav(caller_wav, &err);
        auto radio = read_wav(radio_wav, &err);
        bool before = true, ramp = true, after = true, mm = true, ifb = true;
        for (std::size_t f = 0; f < 96000 && gary && caller && radio; ++f) {
            const float hv = f < 48000 ? gary->samples[f] : 0.0f;
            const float cv = caller->samples[f] * caller_gain;
            for (std::size_t k = 0; k < 2; ++k) {
                const std::size_t i = f * 2 + k;
                const float rv = radio->samples[(f % 12000) * 2 + k];
                CHECK(cap.radio[i] == rv);
                float bleed = 0.0f;
                if (f >= 24000 + 4800)
                    bleed = g6;
                else if (f >= 24000)
                    bleed = g6 * float(double(f - 24000) / 4800.0);
                const float want = (hv + rv * bleed) + cv;
                const bool ok = std::fabs(cap.tx[i] - want) < 1e-6f;
                (f < 24000 ? before : f < 28800 ? ramp : after) &= ok;
                mm = mm && cap.mm[i] + cv == cap.tx[i];
                ifb = ifb && cap.ifb[i] == 0.0f;
            }
        }
        CHECK(before);
        CHECK(ramp);
        CHECK(after);
        CHECK(mm);
        CHECK(ifb);
        auto tx = read_wav(sd + "bus_tx_main.wav", &err);
        bool close = tx.has_value();
        for (std::size_t i = 0; tx && i < cap.tx.size(); ++i)
            close = close && std::fabs(tx->samples[i] - cap.tx[i]) <= 1.0f / 8388608.0f;
        CHECK(close);
    }
    // The same commands give the same files, to the byte (a second take on
    // the same day goes beside the first, never over it).
    {
        run_show(archive, gary_wav, radio_wav, caller_wav, nullptr, nullptr);
        CHECK(fs::exists(sd + "gary_iso_take2.wav"));
        CHECK(fs::exists(sd + "bus_tx_main_take2.wav"));
        CHECK(slurp(sd + "bus_tx_main.wav") == slurp(sd + "bus_tx_main_take2.wav"));
        CHECK(slurp(sd + "radio_iso.wav") == slurp(sd + "radio_iso_take2.wav"));
    }
    // Frame-locked stepping, and a stem that can be read while it is still
    // being written (the header is kept up to date every 5 s).
    {
        ShowAudio a;
        std::string err;
        CHECK(a.play_file("talkback", gary_wav, true, &err));
        CHECK(a.start_recording(dir + "/live", "2026-12-17", 0, false, &err));
        CHECK(!a.start_recording(dir + "/live", "2026-12-17", 0, false, &err));
        for (std::uint64_t fr = 1; fr <= 360; ++fr) // 6 s at 60 fps
            a.step_to_frame(fr, 60, 1);
        CHECK_EQ(a.position(), 288000u);
        auto partial = read_wav(dir + "/live/2026-12-17/stems/talkback_iso.wav", &err);
        CHECK(partial && partial->frames() >= 240000u);
        const auto meters = a.take_meters();
        CHECK(meters[std::size_t(Bus::TalkbackIfb)].peak > 0.3f);
        CHECK(meters[std::size_t(Bus::TxMain)].peak == 0.0f);
        CHECK(a.player("talkback").playing);
        CHECK(a.stop("talkback", &err));
        CHECK(!a.player("talkback").playing);
        CHECK(a.stop_recording(&err));
    }
    // The live clock runs on its own and stops cleanly.
    {
        ShowAudio a;
        std::string err;
        CHECK(a.start_live(&err));
        CHECK(!a.start_live(&err));
        ::usleep(100000);
        a.stop_live();
        CHECK(a.position() >= ShowAudio::kLiveBlock);
        std::printf("live: %llu samples, %llu xruns\n", static_cast<unsigned long long>(a.position()),
                    static_cast<unsigned long long>(a.xruns()));
    }

    fs::remove_all(dir);
    CHECK_DONE();
}
