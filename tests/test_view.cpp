// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The console in a Plasma window: the socket is the group's only, a viewer
// gets the screen through shared memory and never a buffer it still holds,
// its mouse, keys and open requests reach the console, nonsense closes it,
// a screen that changes size makes it reconnect, and nothing but an old
// socket is ever removed from the socket's path.
#include "check.hpp"
#include "playplay/console/local_view.hpp"
#include "playplay/console/view_proto.hpp"

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace playplay;
using namespace playplay::console;
namespace fs = std::filesystem;

namespace {

std::int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

struct Screen {
    std::vector<std::byte> px;
    core::Frame f;
    Screen(std::uint32_t w, std::uint32_t h, std::uint32_t pad, std::uint8_t seed) {
        f.desc = {w, h, core::PixelFormat::BGRA8};
        f.stride = w * 4 + pad;
        px.resize(std::size_t(f.stride) * h);
        for (std::size_t i = 0; i < px.size(); ++i)
            px[i] = std::byte(std::uint8_t(i * 7 + seed));
        f.data = px.data();
    }
    bool same(const std::uint8_t* got) const {
        for (std::uint32_t y = 0; y < f.desc.height; ++y)
            if (std::memcmp(got + std::size_t(y) * f.desc.width * 4, px.data() + std::size_t(y) * f.stride,
                            std::size_t(f.desc.width) * 4) != 0)
                return false;
        return true;
    }
};

// Connects a client while the console's loop runs here (the Hello comes
// from offer()).
bool connect_while_serving(view::Client& c, LocalView& lv, const Screen& s, std::string* why = nullptr) {
    bool ok = false;
    std::atomic<bool> done{false};
    std::thread t([&] {
        ok = c.connect(lv.path(), 3000, why);
        done = true;
    });
    while (!done) {
        lv.poll();
        if (lv.frame_due(now_ns()))
            lv.offer(s.f, now_ns());
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    t.join();
    lv.poll();
    return ok;
}

// Frames a client gets within a short wait.
std::vector<std::uint32_t> frames(view::Client& c, bool* gone = nullptr) {
    std::vector<std::uint32_t> out;
    for (int i = 0; i < 50; ++i) {
        bool g = false;
        for (std::uint32_t b : c.read(&g))
            out.push_back(b);
        if (g) {
            if (gone)
                *gone = true;
            break;
        }
        if (!out.empty())
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return out;
}

void settle(LocalView& lv) {
    for (int i = 0; i < 20; ++i) {
        lv.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

void protocol() {
    view::Open o;
    CHECK_EQ(sizeof(view::Hello), 32u);
    CHECK(!view::type_of("ab", 2));
    CHECK(view::type_of(&o, sizeof o) == view::Msg::Open);
    view::Move m;
    CHECK(!view::decode(&o, sizeof o, m)); // wrong size
    std::uint32_t junk[3] = {99, 0, 0};
    CHECK(!view::type_of(junk, sizeof junk));
    view::Client c;
    CHECK(!c.open("")); // not connected
    CHECK(!c.connect(std::string(200, 'x'), 10));
}

void pictures_and_flow(const fs::path& dir) {
    const std::string sock = (dir / "view.sock").string();
    LocalView lv(sock, 60);
    std::string why;
    CHECK(lv.start(&why));
    struct stat st {};
    CHECK(::stat(sock.c_str(), &st) == 0);
    CHECK_EQ(st.st_mode & 0777, 0660u);

    Screen s(64, 32, 16, 1);
    view::Client c;
    CHECK(connect_while_serving(c, lv, s, &why));
    CHECK_EQ(lv.viewers(), 1u);
    CHECK_EQ(c.hello().width, 64u);
    CHECK_EQ(c.hello().height, 32u);
    CHECK_EQ(c.hello().stride, 256u);
    // The memory can't shrink under the viewer.
    CHECK(::ftruncate(c.memory_fd(), 16) != 0);

    // A first picture, packed (the console's 16 bytes of row padding gone).
    std::int64_t t = now_ns();
    lv.offer(s.f, t);
    auto got = frames(c);
    CHECK_EQ(got.size(), 1u);
    const std::uint32_t first = got.empty() ? 0 : got[0];
    CHECK(s.same(c.pixels(first)));

    // Not sooner than the frame rate.
    CHECK(!lv.frame_due(t + 1'000'000));
    // A second picture goes in the other buffer.
    Screen s2(64, 32, 16, 9);
    t += 20'000'000;
    CHECK(lv.frame_due(t));
    lv.offer(s2.f, t);
    got = frames(c);
    CHECK_EQ(got.size(), 1u);
    const std::uint32_t second = got.empty() ? 0 : got[0];
    CHECK(second != first);
    CHECK(s2.same(c.pixels(second)));
    CHECK(s.same(c.pixels(first))); // untouched: the compositor may still read it

    // Both held: nothing more, however long it waits.
    t += 1'000'000'000;
    CHECK(!lv.frame_due(t));
    Screen s3(64, 32, 16, 77);
    lv.offer(s3.f, t);
    CHECK(frames(c).empty());
    CHECK(s.same(c.pixels(first)));
    CHECK(s2.same(c.pixels(second)));

    // Released: that buffer gets the next picture.
    CHECK(c.release(first));
    settle(lv);
    CHECK(lv.frame_due(t));
    lv.offer(s3.f, t);
    got = frames(c);
    CHECK_EQ(got.size(), 1u);
    CHECK(!got.empty() && got[0] == first);
    CHECK(s3.same(c.pixels(first)));

    // The screen changes size: the viewer is closed and comes back to the new size.
    Screen big(80, 40, 0, 3);
    CHECK(c.release(second));
    settle(lv);
    lv.offer(big.f, t + 2'000'000'000);
    bool gone = false;
    frames(c, &gone);
    CHECK(gone);
    settle(lv);
    CHECK_EQ(lv.viewers(), 0u);
    view::Client c2;
    CHECK(connect_while_serving(c2, lv, big, &why));
    CHECK_EQ(c2.hello().width, 80u);

    lv.stop();
    CHECK(!fs::exists(sock));
}

void input(const fs::path& dir) {
    const std::string sock = (dir / "in.sock").string();
    LocalView lv(sock);
    CHECK(lv.start());
    Screen s(100, 50, 0, 5);
    view::Client c;
    CHECK(connect_while_serving(c, lv, s));
    lv.take_input(); // nothing yet
    CHECK(c.move(10, 20));
    CHECK(c.move(5000, -3)); // kept on the screen
    CHECK(c.button(view::kBtnLeft, true));
    CHECK(c.button(view::kBtnRight, false));
    CHECK(c.key(30, view::kShift | view::kCtrl));
    CHECK(c.key(28, view::kAlt | view::kRepeat));
    CHECK(c.open("edit"));
    settle(lv);
    const auto in = lv.take_input();
    CHECK_EQ(in.size(), 7u);
    if (in.size() == 7) {
        CHECK(in[0].kind == ViewInput::Kind::Move && in[0].x == 10 && in[0].y == 20);
        CHECK(in[1].x == 99 && in[1].y == 0);
        CHECK(in[2].kind == ViewInput::Kind::Button && in[2].down && in[2].button == view::kBtnLeft);
        CHECK(!in[3].down && in[3].button == view::kBtnRight);
        CHECK(in[4].kind == ViewInput::Kind::Key && in[4].key.code == 30 && in[4].key.shift && in[4].key.ctrl &&
              !in[4].key.alt && !in[4].key.repeat);
        CHECK(in[5].key.code == 28 && in[5].key.alt && in[5].key.repeat && !in[5].key.shift);
        CHECK(in[6].kind == ViewInput::Kind::Open && in[6].app == "edit");
    }
    CHECK(lv.take_input().empty());

    // A name that isn't an app's closes the viewer, and nothing is passed on.
    view::Open bad;
    std::memcpy(bad.app, "../x", 4);
    CHECK(::send(c.fd(), &bad, sizeof bad, 0) == ssize_t(sizeof bad));
    settle(lv);
    CHECK(lv.take_input().empty());
    CHECK_EQ(lv.viewers(), 0u);

    // So does a key code out of range, or a short message.
    view::Client c2;
    CHECK(connect_while_serving(c2, lv, s));
    CHECK(c2.key(0x400, 0));
    settle(lv);
    CHECK_EQ(lv.viewers(), 0u);
    view::Client c3;
    CHECK(connect_while_serving(c3, lv, s));
    const std::uint32_t half = std::uint32_t(view::Msg::Move);
    CHECK(::send(c3.fd(), &half, sizeof half, 0) == ssize_t(sizeof half));
    settle(lv);
    CHECK_EQ(lv.viewers(), 0u);
    CHECK(lv.take_input().empty());
}

void limits(const fs::path& dir) {
    // Four viewers at most.
    const std::string sock = (dir / "many.sock").string();
    LocalView lv(sock);
    CHECK(lv.start());
    Screen s(16, 16, 0, 2);
    std::vector<std::unique_ptr<view::Client>> cs;
    for (int i = 0; i < 4; ++i) {
        cs.push_back(std::make_unique<view::Client>());
        CHECK(connect_while_serving(*cs.back(), lv, s));
    }
    view::Client fifth;
    CHECK(!connect_while_serving(fifth, lv, s));
    CHECK_EQ(lv.viewers(), 4u);
    lv.stop();

    // Only an old socket is ever replaced; a file in the way stays.
    const std::string file = (dir / "not-a-socket").string();
    { std::ofstream(file) << "keep me"; }
    LocalView in_the_way(file);
    std::string why;
    CHECK(!in_the_way.start(&why));
    CHECK(why.find("in the way") != std::string::npos);
    CHECK(fs::exists(file));
    LocalView again(sock);
    CHECK(again.start()); // the earlier console's socket is replaced
    LocalView twice(sock);
    CHECK(twice.start()); // (a second console takes it over too)
    CHECK(!LocalView(std::string(200, 'x')).start());
    // A missing console: a clear reason.
    view::Client none;
    CHECK(!none.connect((dir / "nobody.sock").string(), 50, &why));
    CHECK(why.find("isn't running") != std::string::npos);
}

} // namespace

int main() {
    char tmpl[] = "/tmp/playplay-view-XXXXXX";
    const char* d = ::mkdtemp(tmpl);
    CHECK(d != nullptr);
    if (!d)
        CHECK_DONE();
    const fs::path dir(d);
    protocol();
    pictures_and_flow(dir);
    input(dir);
    limits(dir);
    std::error_code ec;
    fs::remove_all(dir, ec);
    CHECK_DONE();
}
