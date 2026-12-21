// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The fabric's dynamic quality: the best rung that fits each link, program
// first, no flapping, resilient rungs on lossy paths.
#include "check.hpp"
#include "playplay/link/quality.hpp"

using namespace playplay::link::quality;

int main() {
    Stream program;
    program.priority = Priority::Program;
    program.density = 0.8;

    Link shm;
    shm.same_host = true;
    CHECK(choose(program, shm) == Rung::Uncompressed); // same box: no compression at all

    Link gig; // a gigabit studio LAN
    gig.net_mbps_free = 940;
    CHECK(choose(program, gig) == Rung::VmxHq);

    Link ten = gig; // 10 GbE: uncompressed ST 2110
    ten.net_mbps_free = 9500;
    CHECK(choose(program, ten) == Rung::Uncompressed);

    Link busy = gig; // a crowded gigabit link
    busy.net_mbps_free = 150;
    CHECK(choose(program, busy) == Rung::VmxLq);
    busy.hw_encoder = true;
    busy.net_mbps_free = 60;
    CHECK(choose(program, busy) == Rung::HwHevc);

    Link wifi = gig; // loses packets: a resilient hardware rung even with room
    wifi.loss = 0.01;
    wifi.hw_encoder = true;
    CHECK(choose(program, wifi) == Rung::HwHevc);
    wifi.hw_encoder = false; // no hardware: best software rung still
    CHECK(choose(program, wifi) == Rung::VmxHq);

    // A still picture needs less, so it gets a better rung on the same link.
    Link tight = gig;
    tight.net_mbps_free = 210;
    Stream slate = program;
    slate.density = 0;
    CHECK(choose(slate, tight) == Rung::VmxHq);
    CHECK(choose(program, tight) != Rung::VmxHq);

    // No CPU to spare and no GPU engine: nothing fits, falls to the leanest.
    Link starved = gig;
    starved.spare_cores = 0;
    CHECK(choose(program, starved) == Rung::VmxLq);

    // Hysteresis: at the edge, it stays down rather than going back up.
    Link edge = gig;
    edge.net_mbps_free = needed_mbps(program, Rung::VmxHq) / headroom(Priority::Program) * 1.1;
    Stream down = program;
    down.current = Rung::VmxSq;
    CHECK(choose(down, edge) == Rung::VmxSq);
    Stream up = program;
    up.current = Rung::VmxHq;
    CHECK(choose(up, edge) == Rung::VmxHq);

    // Program first: on a shared gigabit link the program keeps the best rung
    // and the multiviewer tiles step down.
    std::vector<Stream> all(6, program);
    for (std::size_t i = 1; i < all.size(); ++i)
        all[i].priority = i < 3 ? Priority::Preview : Priority::Tile;
    const auto got = allocate(all, gig);
    CHECK(got[0] == Rung::VmxHq);
    CHECK(got[5] > got[0]);
    CHECK_DONE();
}
