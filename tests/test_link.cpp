// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The frame link and browser inputs: pictures arrive without a copy, stay
// put while the engine holds them, are frame-synced to the house clock, sound
// stays in step, a hostile sender cannot crash the engine, and a browser
// process that dies is restarted while the input keeps its last picture.
#include "../testing/alloc_counter.hpp"
#include "check.hpp"
#include "playplay/link/browser.hpp"
#include "playplay/link/link.hpp"

#include <csignal>
#include <dirent.h>
#include <cstdio>
#include <cstdlib>
#include <sys/mman.h>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

using namespace playplay;
using namespace playplay::link;

namespace {

Format small() {
    Format f;
    f.width = 64;
    f.height = 36;
    return f;
}

core::Tick tick(std::int64_t i) { return {i, core::rates::ntsc_29_97, 0}; }

void send_picture(Sender& tx, std::uint64_t n) {
    std::uint8_t* p = tx.begin_picture();
    CHECK(p != nullptr);
    if (!p)
        return;
    std::memset(p, static_cast<int>(n & 0xff), std::size_t(tx.stride()) * tx.height());
    std::memcpy(p, &n, sizeof n);
    tx.end_picture();
}

std::uint64_t picture_number(const core::Frame& f) {
    std::uint64_t n;
    std::memcpy(&n, f.data, sizeof n);
    return n;
}

void pictures() {
    Receiver rx(small());
    CHECK(rx.ok());
    Sender tx(dup(rx.fd()));
    CHECK(tx.ok());
    CHECK_EQ(tx.width(), 64u);

    core::FrameRef out;
    CHECK(!rx.take(tick(0), out));
    CHECK(!out);
    CHECK_EQ(rx.stats().empty, 1u);

    send_picture(tx, 1);
    CHECK(rx.take(tick(1), out));
    CHECK(out && picture_number(*out) == 1);
    CHECK(out->desc.format == core::PixelFormat::BGRA8);
    CHECK_EQ(out->stride, 64u * 4);
    CHECK(!rx.take(tick(2), out)); // no new picture: repeat the last
    CHECK_EQ(picture_number(*out), 1u);
    CHECK_EQ(rx.stats().repeats, 1u);

    // Sender faster than the house rate: the newest picture wins.
    send_picture(tx, 2);
    send_picture(tx, 3);
    send_picture(tx, 4);
    CHECK(rx.take(tick(3), out));
    CHECK_EQ(picture_number(*out), 4u);
    CHECK_EQ(rx.stats().skipped, 2u);

    // A picture held downstream stays untouched however much the sender draws.
    core::FrameRef held = out;
    for (std::uint64_t n = 5; n < 500; ++n) {
        send_picture(tx, n);
        if (n % 3 == 0)
            rx.take(tick(static_cast<std::int64_t>(n)), out);
    }
    CHECK_EQ(picture_number(*held), 4u);
    CHECK_EQ(reinterpret_cast<std::uint8_t*>(held->data)[100], 4);
    held.reset();
    out.reset();
    // Once released, the sender can use every slot again.
    for (std::uint64_t n = 500; n < 520; ++n) {
        send_picture(tx, n);
        rx.take(tick(static_cast<std::int64_t>(n)), out);
        CHECK(out && picture_number(*out) == n);
    }
    CHECK_EQ(rx.stats().bad_header, 0u);
}

void audio() {
    Receiver rx(small());
    Sender tx(dup(rx.fd()));
    std::vector<float> buf(4096 * 2), got(2048 * 2);
    std::int64_t sent = 0;
    float next = 1.0f;
    bool in_order = true;
    float expect = 1.0f;
    for (std::int64_t i = 0; i < 300; ++i) {
        const auto n = static_cast<std::uint32_t>(
            core::samples_in_frame(i, core::rates::ntsc_29_97, core::rates::audio_48k));
        for (std::uint32_t k = 0; k < n; ++k, next += 1.0f)
            buf[k * 2] = buf[k * 2 + 1] = next;
        sent += tx.push_audio(buf.data(), n);
        rx.pull_audio(got.data(), n);
        for (std::uint32_t k = 0; k < n; ++k, expect += 1.0f)
            in_order = in_order && got[k * 2] == expect && got[k * 2 + 1] == expect;
    }
    CHECK(in_order); // 8008 samples per 5 frames, every one in order
    CHECK_EQ(sent, core::samples_before_frame(300, core::rates::ntsc_29_97, core::rates::audio_48k));
    CHECK_EQ(rx.stats().audio_underruns, 0u);
    rx.pull_audio(got.data(), 1601); // sender stopped: silence, counted
    CHECK(got[0] == 0.0f && got[3201] == 0.0f);
    CHECK_EQ(rx.stats().audio_underruns, 1u);
    for (int i = 0; i < 8; ++i) // sender runs far ahead: the reader jumps to stay in sync
        tx.push_audio(buf.data(), 1601);
    rx.pull_audio(got.data(), 1601);
    CHECK_EQ(rx.stats().audio_resyncs, 1u);
}

void hostile_sender() {
    Receiver rx(small());
    auto* raw = static_cast<Header*>(
        mmap(nullptr, sizeof(Header), PROT_READ | PROT_WRITE, MAP_SHARED, rx.fd(), 0));
    CHECK(raw != MAP_FAILED);
    core::FrameRef out;
    raw->latest.store(99);
    rx.take(tick(0), out);
    raw->latest.store(-7);
    rx.take(tick(1), out);
    raw->latest.store(2);
    raw->seq[2].store(5);
    raw->state[2].store(Ready);
    rx.take(tick(2), out); // takes slot 2
    CHECK(out);
    raw->state[2].store(Ready); // pretend slot 2 is ready again while we hold it
    raw->seq[2].store(6);
    rx.take(tick(3), out); // must not hand out a slot that is still referenced
    raw->audio_write.store(0);
    std::vector<float> got(1602 * 2);
    rx.pull_audio(got.data(), 1601);
    std::memset(raw->status, 'x', sizeof raw->status); // no terminator
    CHECK_EQ(rx.sender_status().size(), sizeof raw->status);
    CHECK(rx.stats().bad_header >= 2);
    CHECK(ftruncate(rx.fd(), 4096) != 0); // sealed: cannot be shrunk under us
    munmap(raw, sizeof(Header));
}

void over_socket() {
    Receiver rx(small());
    char path[] = "/tmp/pp-link-XXXXXX";
    CHECK(mkdtemp(path) != nullptr);
    const std::string sock = std::string(path) + "/s";
    const int ls = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strcpy(addr.sun_path, sock.c_str());
    CHECK(bind(ls, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0);
    CHECK(listen(ls, 1) == 0);
    std::thread srv([&] {
        const int c = accept(ls, nullptr, nullptr);
        CHECK(rx.send_fd(c));
        close(c);
    });
    std::string err;
    auto tx = Sender::connect(sock, &err);
    srv.join();
    close(ls);
    unlink(sock.c_str());
    rmdir(path);
    CHECK(tx && tx->ok());
    if (tx) {
        send_picture(*tx, 77);
        core::FrameRef out;
        CHECK(rx.take(tick(0), out));
        CHECK(out && picture_number(*out) == 77);
    }
}

void air_path_gate() {
    Receiver rx(small());
    Sender tx(dup(rx.fd()));
    LinkSource src("browser", rx);
    std::vector<float> chunk(1602 * 2, 0.25f);
    core::FrameRef out;
    for (std::int64_t i = 0; i < 10; ++i) {
        send_picture(tx, static_cast<std::uint64_t>(i));
        tx.push_audio(chunk.data(), 1601);
        src.process(tick(i), nullptr, 0, out);
    }
    const auto allocs = testing::heap_allocations();
    for (std::int64_t i = 10; i < 20010; ++i) {
        if (i % 2)
            send_picture(tx, static_cast<std::uint64_t>(i)); // a 15 fps page on a 29.97 input
        tx.push_audio(chunk.data(), static_cast<std::uint32_t>(core::samples_in_frame(
                                        i, core::rates::ntsc_29_97, core::rates::audio_48k)));
        src.process(tick(i), nullptr, 0, out);
    }
    const auto n = testing::heap_allocations() - allocs;
    std::printf("browser input: %llu heap allocations in 20000 ticks\n", static_cast<unsigned long long>(n));
    CHECK_EQ(n, 0u);
    CHECK(src.audio_frames() == 1601 || src.audio_frames() == 1602);
    CHECK(src.audio()[0] == 0.25f);
    out.reset();
}

// The first process whose command line holds both words, or 0.
int find_process(const char* a, const char* b) {
    DIR* proc = opendir("/proc");
    if (!proc)
        return 0;
    int found = 0;
    while (dirent* e = readdir(proc)) {
        const int pid = std::atoi(e->d_name);
        if (pid <= 0 || pid == getpid())
            continue;
        char path[64];
        std::snprintf(path, sizeof path, "/proc/%d/cmdline", pid);
        std::FILE* f = std::fopen(path, "rb");
        if (!f)
            continue;
        char buf[4096];
        const std::size_t n = std::fread(buf, 1, sizeof buf - 1, f);
        std::fclose(f);
        for (std::size_t i = 0; i < n; ++i)
            if (buf[i] == 0)
                buf[i] = ' ';
        buf[n] = 0;
        if (std::strstr(buf, a) && std::strstr(buf, b)) {
            found = pid;
            break;
        }
    }
    closedir(proc);
    return found;
}

void browser_process(const char* host) {
    BrowserConfig cfg;
    cfg.backend = "test";
    cfg.host_path = host;
    cfg.url = "https://example.invalid/graphics";
    cfg.format = small();
    cfg.transparent = false;
    BrowserInput in(cfg);
    std::string err;
    CHECK(in.start(&err));
    if (!err.empty())
        std::fprintf(stderr, "%s\n", err.c_str());
    LinkSource src("browser", in.receiver());

    // A cold start can be slow (the first boot of a VM reads the browser
    // libraries from disk), so wait for the first picture before timing.
    for (int i = 0; i < 300 && !in.receiver().alive(now_ns()); ++i) {
        usleep(50'000);
        in.poll();
    }
    CHECK(in.receiver().alive(now_ns()));

    // Run the house clock for about a second.
    core::FrameRef out;
    std::uint64_t last = 0;
    bool increasing = true, sound = false;
    const std::int64_t t0 = now_ns();
    for (std::int64_t i = 0; i < 30; ++i) {
        const std::int64_t due = t0 + core::frame_to_ns(i, core::rates::ntsc_29_97);
        while (now_ns() < due)
            usleep(1000);
        src.process(tick(i), nullptr, 0, out);
        if (out) {
            const std::uint64_t n = picture_number(*out);
            increasing = increasing && n >= last;
            last = n;
        }
        for (std::uint32_t k = 0; k < src.audio_frames() * 2; ++k)
            sound = sound || src.audio()[k] != 0.0f;
    }
    CHECK(out);
    CHECK(increasing);
    CHECK(last >= 15);
    CHECK(sound);
    CHECK(in.receiver().alive(now_ns()));
    CHECK(in.receiver().sender_status().find("example.invalid") != std::string::npos);

    CHECK(in.navigate("https://example.invalid/other"));
    usleep(200'000);
    CHECK(in.receiver().sender_status().find("/other") != std::string::npos);

    // The browser dies: the input keeps its last picture, and it comes back.
    in.poll();
    CHECK(in.running());
    // Find the child and kill it hard.
    // Read /proc directly: the OS image has no pgrep.
    const int pid = find_process("playplay-browser-host", "example.invalid");
    CHECK(pid > 0);
    if (pid > 0)
        kill(pid, SIGKILL);
    usleep(100'000);
    in.poll();
    src.process(tick(100), nullptr, 0, out); // may pick up the very last picture it drew
    const auto* last_good = out.get();
    src.process(tick(101), nullptr, 0, out);
    CHECK(out && out.get() == last_good); // the input holds the last good picture
    for (int i = 0; i < 30 && in.restarts() == 0; ++i) {
        usleep(100'000);
        in.poll();
    }
    CHECK_EQ(in.restarts(), 1u);
    usleep(300'000);
    src.process(tick(102), nullptr, 0, out);
    CHECK(out);
    out.reset();
    in.stop();
    CHECK(!in.running());
}

} // namespace

int main(int argc, char** argv) {
    pictures();
    audio();
    hostile_sender();
    over_socket();
    air_path_gate();
    if (argc > 1)
        browser_process(argv[1]);
    else
        std::puts("no browser host given: skipping the process test");
    CHECK_DONE();
}
