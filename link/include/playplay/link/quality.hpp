// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Dynamic quality for the studio fabric: which form a picture stream takes
// on each link, so that every link carries the best picture it can without
// ever running out of room.
//
// The rungs, best first:
//   uncompressed   same host (shared memory, PipeWire/dma-buf) or ST 2110-20 on fat links
//   vmx-hq/sq/lq   Open Media Transport's VMX intra codec (4:2:2 + alpha, one CPU core at
//                  1080p60), the NDI-style studio LAN rung
//   hw-hevc/av1    low-latency hardware long-GOP inside SRT, for Wi-Fi, remote sites and
//                  links that lose packets
//
// The controller looks at three things: how dense the picture is (motion and
// detail, 0 to 1, from the encoder's own stats), how much room the buses have
// (PCIe and memory bandwidth free at both ends), and the network (bitrate
// free, round trip, loss). Program and air feeds are given room first;
// previews and multiviewer tiles step down first. It moves down at once when
// a rung stops fitting, and up only when the better rung fits with room to
// spare, so it never flaps; the sender switches on a frame boundary.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>
#include <vector>

namespace playplay::link::quality {

enum class Rung { Uncompressed, VmxHq, VmxSq, VmxLq, HwHevc, HwAv1 };
enum class Priority { Program = 0, Preview = 1, Tile = 2 };

struct RungInfo {
    Rung rung;
    std::string_view name;
    double mbps_1080p60;   ///< typical bitrate for a dense 1080p60 picture
    double cores_1080p60;  ///< CPU cores to encode it (0 for hardware or none)
    bool hardware;         ///< needs a GPU video engine
    bool resilient;        ///< copes with loss and long round trips (SRT, long-GOP)
};

inline constexpr std::array<RungInfo, 6> kRungs = {{
    {Rung::Uncompressed, "uncompressed", 2000, 0, false, false}, // 1080p60 4:2:2 8-bit
    {Rung::VmxHq, "vmx-hq", 200, 1, false, false},
    {Rung::VmxSq, "vmx-sq", 130, 1, false, false},
    {Rung::VmxLq, "vmx-lq", 90, 1, false, false},
    {Rung::HwHevc, "hw-hevc", 25, 0, true, true},
    {Rung::HwAv1, "hw-av1", 15, 0, true, true},
}};

inline const RungInfo& info(Rung r) { return kRungs[std::size_t(r)]; }

struct Stream {
    int width = 1920;
    int height = 1080;
    double fps = 60;
    double density = 0.5;  ///< 0 a still slate .. 1 confetti in the rain
    Priority priority = Priority::Preview;
    Rung current = Rung::VmxHq;
};

struct Link {
    bool same_host = false;      ///< shared memory: no network at all
    double net_mbps_free = 1000; ///< what the network path can take now
    double rtt_ms = 0.5;
    double loss = 0;             ///< fraction of packets lost
    double bus_gbps_free = 16;   ///< PCIe / memory bandwidth free, the tighter end
    double spare_cores = 4;      ///< CPU cores free for software encoding at the sender
    bool hw_encoder = false;     ///< a GPU video engine at the sender
};

/// Mb/s this stream needs on a rung: scaled by pixels and frame rate, and for
/// compressed rungs by how dense the picture is.
inline double needed_mbps(const Stream& s, Rung r) {
    const double scale = double(s.width) * s.height * s.fps / (1920.0 * 1080 * 60);
    const double dens = r == Rung::Uncompressed ? 1.0 : 0.45 + 0.75 * std::clamp(s.density, 0.0, 1.0);
    return info(r).mbps_1080p60 * scale * dens;
}

inline double needed_cores(const Stream& s, Rung r) {
    return info(r).cores_1080p60 * double(s.width) * s.height * s.fps / (1920.0 * 1080 * 60);
}

/// How much of the free room a priority may plan to use.
inline double headroom(Priority p) { return p == Priority::Program ? 0.8 : p == Priority::Preview ? 0.6 : 0.4; }

/// True when the stream fits on the rung with `fraction` of what is free.
inline bool fits(const Stream& s, Rung r, const Link& l, double fraction) {
    const RungInfo& ri = info(r);
    if (ri.hardware && !l.hw_encoder)
        return false;
    if (needed_cores(s, r) > l.spare_cores * fraction + 1e-9)
        return false;
    const double mbps = needed_mbps(s, r);
    if (mbps / 1000 > l.bus_gbps_free * 8 * fraction) // GB/s -> Gb/s
        return false;
    if (l.same_host)
        return true;
    if (r == Rung::Uncompressed && l.net_mbps_free < 9000) // only on 10 GbE and up (ST 2110)
        return false;
    // A path that loses packets or has a long round trip wants a resilient rung.
    if ((l.loss > 0.002 || l.rtt_ms > 20) && !ri.resilient && l.hw_encoder)
        return false;
    return mbps <= l.net_mbps_free * fraction;
}

/// The best rung for one stream on one link. Moves down at once; moves up
/// only when the better rung fits with a quarter more room than it needs.
inline Rung choose(const Stream& s, const Link& l) {
    const double room = headroom(s.priority);
    for (const RungInfo& ri : kRungs) {
        const bool up = ri.rung < s.current;
        if (fits(s, ri.rung, l, up ? room / 1.25 : room))
            return ri.rung;
    }
    return l.hw_encoder ? Rung::HwAv1 : Rung::VmxLq; // the leanest there is; the link is overcommitted
}

/// Share one link between many streams: program first, then previews, then
/// tiles, each taking the best rung that fits what is left.
inline std::vector<Rung> allocate(std::vector<Stream> streams, Link l) {
    std::vector<std::size_t> order(streams.size());
    for (std::size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::stable_sort(order.begin(), order.end(),
                     [&](std::size_t a, std::size_t b) { return streams[a].priority < streams[b].priority; });
    std::vector<Rung> out(streams.size(), Rung::VmxLq);
    for (std::size_t i : order) {
        const Rung r = choose(streams[i], l);
        out[i] = r;
        const double used = needed_mbps(streams[i], r);
        if (!l.same_host)
            l.net_mbps_free = std::max(0.0, l.net_mbps_free - used);
        l.bus_gbps_free = std::max(0.0, l.bus_gbps_free - used / 8000);
        l.spare_cores = std::max(0.0, l.spare_cores - needed_cores(streams[i], r));
    }
    return out;
}

} // namespace playplay::link::quality
