// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The aircheck: piece names, splitting at a PAT once a piece is old enough,
// whole packets only, pruning by age, size and free space (and never a file
// it didn't make), saving a clip, and the real thing in the I/O hub with the
// encoder when this build has one.
#include "check.hpp"
#include "playplay/console/aircheck.hpp"
#include "playplay/console/io.hpp"
#include "playplay/core/frame_pool.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace playplay;
using namespace playplay::console;
namespace fs = std::filesystem;

namespace {

std::vector<std::uint8_t> packet(bool pat, std::uint8_t fill) {
    std::vector<std::uint8_t> p(188, fill);
    p[0] = 0x47;
    if (pat) {
        p[1] = 0x40;
        p[2] = 0x00;
    } else {
        p[1] = 0x01; // PID 0x100, no unit start
        p[2] = 0x00;
    }
    p[3] = 0x10;
    return p;
}

std::vector<std::uint8_t> run(bool pat_first, int n, std::uint8_t fill) {
    std::vector<std::uint8_t> out;
    for (int i = 0; i < n; ++i) {
        auto p = packet(pat_first && i == 0, fill);
        out.insert(out.end(), p.begin(), p.end());
    }
    return out;
}

std::string slurp(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

void set_mtime(const std::string& path, std::int64_t t) {
    timespec ts[2]{};
    ts[0].tv_sec = ts[1].tv_sec = static_cast<time_t>(t);
    ::utimensat(AT_FDCWD, path.c_str(), ts, 0);
}

void names() {
    const std::int64_t t = 1797400000; // 2026-12-16 UTC
    const std::string n = aircheck_name(t);
    CHECK(n.rfind("aircheck-2026", 0) == 0 && n.size() == 28);
    std::int64_t back = 0;
    CHECK(aircheck_parse(n, &back) && back == t);
    for (const char* bad : {"aircheck-20261216T0546Z.ts", "aircheck-2026121xT054600Z.ts", "aircheck-20261216T054600Z.mp4",
                            "show-20261216T054600Z.ts", "aircheck-20261316T054600Z.ts", "aircheck-20261216-054600Z.ts"})
        CHECK(!aircheck_parse(bad, nullptr));
}

void splits_at_a_pat(const fs::path& dir) {
    AircheckRing ring(dir.string());
    ring.configure(10, 24, 0, 0);
    std::string err;
    const std::int64_t t0 = 1797400000;
    // Bytes before the first PAT can't be played alone: they're dropped.
    CHECK(ring.write(run(false, 3, 1), t0, &err));
    CHECK(ring.pieces().empty());
    CHECK(ring.write(run(true, 4, 2), t0, &err));
    CHECK(ring.write(run(true, 4, 3), t0 + 5, &err)); // not old enough: same piece
    // Old enough, but no PAT yet: still the same piece.
    CHECK(ring.write(run(false, 2, 4), t0 + 11, &err));
    // A PAT in the middle of a write starts the next piece right there.
    auto mixed = run(false, 2, 5);
    auto next = run(true, 3, 6);
    mixed.insert(mixed.end(), next.begin(), next.end());
    // And a torn packet at the end is never written.
    mixed.insert(mixed.end(), 50, 0xEE);
    CHECK(ring.write(mixed, t0 + 12, &err));
    auto ps = ring.pieces();
    CHECK_EQ(ps.size(), 2u);
    if (ps.size() == 2) {
        CHECK_EQ(ps[0].start, t0);
        CHECK_EQ(ps[0].bytes, 188u * 12);
        CHECK(!ps[0].open && ps[1].open);
        CHECK_EQ(ps[1].start, t0 + 12);
        CHECK_EQ(ps[1].bytes, 188u * 3);
        const std::string b = slurp(ps[1].path);
        CHECK(b.size() >= 3 && static_cast<unsigned char>(b[0]) == 0x47 && static_cast<unsigned char>(b[1]) == 0x40);
    }
    ring.close();
    CHECK(!ring.pieces().back().open);
}

void prunes(const fs::path& dir) {
    fs::create_directories(dir);
    AircheckRing ring(dir.string());
    ring.configure(10, 1, 0, 0); // keep one hour
    const std::int64_t now = 1797400000;
    std::string err;
    // Four closed pieces, an hour apart, and an open one now.
    for (int i = 4; i >= 1; --i) {
        CHECK(ring.write(run(true, 10, std::uint8_t(i)), now - i * 3600, &err));
        ring.close();
        set_mtime(ring.pieces().back().path, now - i * 3600 + 60);
    }
    CHECK(ring.write(run(true, 10, 9), now, &err));
    // Things it didn't make stay, whatever they look like.
    std::ofstream(dir / "notes.ts") << "mine";
    std::ofstream(dir / "aircheck-old.ts") << "mine too";
    fs::create_symlink(dir / "notes.ts", dir / aircheck_name(now - 9 * 3600));
    CHECK_EQ(ring.pieces().size(), 5u);
    std::size_t space = 9;
    // Pieces that ended more than an hour ago go: three of the four.
    CHECK_EQ(ring.prune(now, &space), 3u);
    CHECK_EQ(space, 0u);
    auto ps = ring.pieces();
    CHECK_EQ(ps.size(), 2u);
    CHECK(fs::exists(dir / "notes.ts") && fs::exists(dir / "aircheck-old.ts"));
    CHECK(fs::is_symlink(dir / aircheck_name(now - 9 * 3600)));
    // Over the size cap: the oldest closed piece goes, never the open one.
    ring.configure(10, 24, 188 * 10, 0);
    CHECK_EQ(ring.prune(now, &space), 1u);
    CHECK_EQ(space, 1u);
    ps = ring.pieces();
    CHECK(ps.size() == 1 && ps[0].open);
    // An impossible free-space floor still keeps the open piece.
    ring.configure(10, 24, 0, ~std::uint64_t(0));
    CHECK_EQ(ring.prune(now, &space), 0u);
    CHECK_EQ(ring.pieces().size(), 1u);
    ring.close();
}

void saves(const fs::path& dir, const fs::path& out) {
    AircheckRing ring(dir.string());
    ring.configure(10, 24, 0, 0);
    const std::int64_t t0 = 1797400000;
    std::string err;
    CHECK(ring.write(run(true, 2, 1), t0, &err));
    CHECK(ring.write(run(true, 2, 2), t0 + 20, &err));
    CHECK(ring.write(run(true, 2, 3), t0 + 40, &err));
    ring.close();
    auto ps = ring.pieces();
    CHECK_EQ(ps.size(), 3u);
    if (ps.size() != 3)
        return;
    set_mtime(ps[0].path, t0 + 19);
    set_mtime(ps[1].path, t0 + 39);
    set_mtime(ps[2].path, t0 + 59);
    // t0+25 to t0+45 touches the second and third pieces.
    const std::string clip = (out / "clip.ts").string();
    CHECK(ring.save(t0 + 25, t0 + 45, clip, &err));
    CHECK(slurp(clip) == slurp(ps[1].path) + slurp(ps[2].path));
    CHECK(!fs::exists(clip + ".part"));
    CHECK(!ring.save(t0 + 25, t0 + 45, clip, &err) && err.find("already there") != std::string::npos);
    CHECK(!ring.save(t0 + 100, t0 + 200, (out / "none.ts").string(), &err) &&
          err.find("nothing") != std::string::npos);
    CHECK(!ring.save(t0 + 45, t0 + 25, (out / "back.ts").string(), &err));
}

template <class F> bool wait_for(F f, int ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (f())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return f();
}

void in_the_hub(const fs::path& root) {
    const core::FrameDesc video{320, 180, core::PixelFormat::UYVY};
    IoHub::Options o;
    o.cameras = 0;
    o.video = video;
    o.roots = {(root / "none").string(), (root / "none").string(), (root / "none").string()};
    o.query = false;
    o.hardware = false;
    o.recordings = (root / "Recordings").string();
    o.aircheck = (root / "aircheck").string();
    IoHub hub(o);
    std::string err;
    AircheckConfig c;
    c.segment_s = 10;
    c.min_free_gb = 0;
    if (!IoHub::encoder()) {
        CHECK(!hub.set_aircheck(c, &err) && err.find("encoder") != std::string::npos);
        std::puts("aircheck in the hub: skipped, this build has no H.264 encoder");
        return;
    }
    CHECK(hub.set_aircheck(c, &err));
    CHECK(hub.aircheck().state == "recording");
    core::FramePool prog(video, 4);
    std::uint8_t shade = 0x10;
    const bool wrote = wait_for([&] {
        FrameRef p = prog.acquire();
        if (p)
            std::memset(p->data, shade += 3, std::size_t(p->stride) * p->desc.height);
        hub.offer(p);
        return hub.aircheck().bytes > 20000;
    }, 10000);
    CHECK(wrote);
    const auto st = hub.aircheck();
    CHECK(st.on && st.pieces >= 1);
    // Everything in the folder starts with a PAT.
    for (const auto& e : fs::directory_iterator(root / "aircheck")) {
        const std::string b = slurp(e.path().string());
        CHECK(b.size() > 188 && static_cast<unsigned char>(b[1]) == 0x40 && b[2] == 0);
    }
    std::string name;
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    CHECK(hub.save_aircheck(now - 120, now + 1, &name, &err));
    CHECK(name.rfind("aircheck-", 0) == 0);
    CHECK(!hub.save_aircheck(now - 99999, now - 99000, &name, &err) && err.find("nothing") != std::string::npos);
    bool saved = false;
    CHECK(wait_for([&] {
        for (auto& [level, text] : hub.take_alerts())
            saved |= level == "info" && text.find("is saved in Recordings") != std::string::npos;
        return saved;
    }, 10000));
    CHECK(fs::exists(root / "Recordings" / name) && fs::file_size(root / "Recordings" / name) > 188);
    // Off: it stops, and keeps what it has.
    c.on = false;
    CHECK(hub.set_aircheck(c, &err));
    CHECK(hub.aircheck().state == "off");
    CHECK(!fs::is_empty(root / "aircheck"));
    hub.stop();
}

} // namespace

int main() {
    char tmpl[] = "/tmp/playplay-aircheck-XXXXXX";
    const char* made = ::mkdtemp(tmpl);
    CHECK(made != nullptr);
    if (!made)
        CHECK_DONE();
    const fs::path root = made;
    names();
    splits_at_a_pat(root / "split");
    prunes(root / "prune");
    saves(root / "save", root / "out");
    in_the_hub(root / "hub");
    std::error_code ec;
    fs::remove_all(root, ec);
    CHECK_DONE();
}
