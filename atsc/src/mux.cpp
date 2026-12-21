// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/atsc/mux.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace playplay::atsc {

namespace {

constexpr std::int64_t k27PerMs = 27000;
constexpr std::int64_t kWrap33 = std::int64_t(1) << 33;
constexpr std::int64_t kEitSlot = 3 * 3600; ///< one EIT-k covers three hours
constexpr std::size_t kEitCount = 4;        ///< EIT-0 .. EIT-3: A/65's minimum, twelve hours
constexpr std::int64_t kPcrPeriod = 30 * k27PerMs;

void put_ts(std::uint8_t* p, unsigned prefix, std::int64_t ts) {
    ts &= kWrap33 - 1;
    p[0] = static_cast<std::uint8_t>((prefix << 4) | ((ts >> 29) & 0x0E) | 1);
    p[1] = static_cast<std::uint8_t>(ts >> 22);
    p[2] = static_cast<std::uint8_t>(((ts >> 14) & 0xFE) | 1);
    p[3] = static_cast<std::uint8_t>(ts >> 7);
    p[4] = static_cast<std::uint8_t>(((ts << 1) & 0xFE) | 1);
}

} // namespace

AtscMux::AtscMux(MuxOptions opt) : opt_(std::move(opt)) {
    if (opt_.rate_bps < 1000000)
        opt_.rate_bps = kAtscMuxRate;
    for (const Channel& ch : opt_.channels) {
        first_stream_.push_back(streams_.size());
        Stream v;
        v.pid = ch.video_pid;
        v.stream_id = 0xE0;
        streams_.push_back(std::move(v));
        for (const AudioStream& a : ch.audio) {
            Stream s;
            s.pid = a.pid;
            s.stream_id = 0xBD; // AC-3 in ATSC rides in private_stream_1
            streams_.push_back(std::move(s));
        }
    }
    events_.resize(opt_.channels.size());
    build_tables();
}

std::int64_t AtscMux::utc() const {
    if (opt_.utc_now)
        return opt_.utc_now();
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::size_t AtscMux::packets_for(double seconds) const noexcept {
    return static_cast<std::size_t>(seconds * double(opt_.rate_bps) / (188.0 * 8.0) + 0.5);
}

std::int64_t AtscMux::now_27m() const noexcept {
    // Slot n starts n * 188 * 8 bits into the stream. The PCR counts from
    // 27 MHz * that time; a large start keeps timestamps clear of zero.
    const std::uint64_t bits = slot_ * 188u * 8u;
    const std::uint64_t r = opt_.rate_bps;
    return static_cast<std::int64_t>((bits / r) * 27000000u + (bits % r) * 27000000u / r) + 27000000;
}

std::uint8_t& AtscMux::pid_cc(std::uint16_t pid) {
    for (auto& [p, c] : table_cc_)
        if (p == pid)
            return c;
    table_cc_.emplace_back(pid, 0);
    return table_cc_.back().second;
}

void AtscMux::set_packets(Table& t, std::span<const Bytes> sections) {
    t.packets.clear();
    std::uint8_t cc = 0; // the real counter goes in when each packet is sent
    for (const Bytes& s : sections)
        packetize_section(t.pid, s, cc, t.packets);
    t.at = 0;
}

void AtscMux::build_tables() {
    tables_.clear();
    auto add = [&](Kind kind, std::size_t index, std::uint16_t pid, std::int64_t period_ms, std::int64_t phase_ms) {
        Table t;
        t.kind = kind;
        t.index = index;
        t.pid = pid;
        t.period_27m = period_ms * k27PerMs;
        t.next_27m = now_27m() + phase_ms * k27PerMs;
        tables_.push_back(std::move(t));
    };
    // Repetition: A/53 asks PAT every 100 ms and PMT every 400 ms; A/65 asks
    // MGT 150 ms, VCT 400 ms, STT 1 s, EIT-0 0.5 s. Each goes a little sooner.
    add(Kind::Pat, 0, kPatPid, 90, 0);
    for (std::size_t c = 0; c < opt_.channels.size(); ++c)
        add(Kind::Pmt, c, opt_.channels[c].pmt_pid, 300, 5 + std::int64_t(c));
    add(Kind::Mgt, 0, kPsipPid, 140, 10);
    add(Kind::Tvct, 0, kPsipPid, 350, 20);
    add(Kind::Stt, 0, kPsipPid, 950, 30);
    for (std::size_t k = 0; k < kEitCount; ++k)
        add(Kind::Eit, k, static_cast<std::uint16_t>(kEitPidBase + k), k == 0 ? 450 : 2000, 40 + 10 * std::int64_t(k));

    const Bytes pat = make_pat(opt_.tsid, opt_.channels);
    const Bytes tvct = make_tvct(opt_.tsid, opt_.channels);
    for (Table& t : tables_) {
        if (t.kind == Kind::Pat)
            set_packets(t, std::span(&pat, 1));
        else if (t.kind == Kind::Pmt) {
            const Bytes pmt = make_pmt(opt_.channels[t.index]);
            set_packets(t, std::span(&pmt, 1));
        } else if (t.kind == Kind::Tvct) {
            set_packets(t, std::span(&tvct, 1));
        } else if (t.kind == Kind::Stt) {
            const Bytes stt = make_stt(utc()); // rebuilt with the time each time it is sent
            set_packets(t, std::span(&stt, 1));
        }
    }
    rebuild_eits(utc());
}

void AtscMux::rebuild_eits(std::int64_t now_utc) {
    const std::int64_t base = now_utc - (now_utc % kEitSlot);
    if (!eit_dirty_ && base == eit_base_utc_)
        return;
    if (eit_base_utc_ >= 0)
        eit_version_ = static_cast<std::uint8_t>((eit_version_ + 1) & 0x1F);
    eit_base_utc_ = base;
    eit_dirty_ = false;

    std::vector<std::uint32_t> eit_bytes(kEitCount, 0);
    for (Table& t : tables_) {
        if (t.kind != Kind::Eit)
            continue;
        const std::int64_t from = base + kEitSlot * std::int64_t(t.index), to = from + kEitSlot;
        std::vector<Bytes> sections;
        for (std::size_t c = 0; c < opt_.channels.size(); ++c) {
            std::vector<Event> in;
            for (const Event& e : events_[c])
                if (e.start_utc < to && e.start_utc + std::int64_t(e.seconds) > from)
                    in.push_back(e);
            sections.push_back(make_eit(opt_.channels[c], in, eit_version_));
            eit_bytes[t.index] += static_cast<std::uint32_t>(sections.back().size());
        }
        set_packets(t, sections);
    }
    const Bytes tvct = make_tvct(opt_.tsid, opt_.channels);
    const Bytes mgt = make_mgt(static_cast<std::uint32_t>(tvct.size()), 0, eit_bytes, eit_version_, eit_version_);
    for (Table& t : tables_)
        if (t.kind == Kind::Mgt)
            set_packets(t, std::span(&mgt, 1));
}

void AtscMux::set_events(std::size_t ch, std::vector<Event> events) {
    if (ch >= events_.size())
        return;
    std::sort(events.begin(), events.end(), [](const Event& a, const Event& b) { return a.start_utc < b.start_utc; });
    events_[ch] = std::move(events);
    eit_dirty_ = true;
}

std::int64_t AtscMux::to_mux(std::int64_t t90) noexcept {
    if (!started_) {
        offset_90k_ = now_27m() / 300 + opt_.delay_90k - t90;
        started_ = true;
    }
    return t90 + offset_90k_;
}

void AtscMux::enqueue_pes(Stream& s, std::span<const std::uint8_t> payload, std::int64_t pts, std::int64_t dts,
                          bool with_dts) {
    std::uint8_t head[19];
    std::size_t hn = 0;
    head[hn++] = 0;
    head[hn++] = 0;
    head[hn++] = 1;
    head[hn++] = s.stream_id;
    const std::size_t opt_len = with_dts ? 10 : 5;
    const std::size_t pes_len = s.stream_id == 0xE0 ? 0 : 3 + opt_len + payload.size();
    head[hn++] = static_cast<std::uint8_t>(pes_len > 0xFFFF ? 0 : pes_len >> 8);
    head[hn++] = static_cast<std::uint8_t>(pes_len > 0xFFFF ? 0 : pes_len);
    head[hn++] = 0x84; // '10', data_alignment_indicator
    head[hn++] = with_dts ? 0xC0 : 0x80;
    head[hn++] = static_cast<std::uint8_t>(opt_len);
    put_ts(head + hn, with_dts ? 3 : 2, pts);
    hn += 5;
    if (with_dts) {
        put_ts(head + hn, 1, dts);
        hn += 5;
    }

    const std::int64_t deadline = dts * 300;
    const std::size_t total = hn + payload.size();
    std::size_t done = 0;
    bool first = true;
    while (done < total) {
        if (s.queue.size() >= max_queue_) {
            s.queue.pop_front();
            ++stats_.dropped_packets;
        }
        Pkt pk;
        pk.deadline_27m = deadline;
        std::uint8_t* p = pk.bytes.data();
        const std::size_t left = total - done;
        const std::size_t room = 184;
        p[0] = 0x47;
        p[1] = static_cast<std::uint8_t>((first ? 0x40u : 0u) | ((s.pid >> 8) & 0x1Fu));
        p[2] = static_cast<std::uint8_t>(s.pid);
        std::size_t o = 4;
        if (left < room) {
            // Last packet: an adaptation field pads it out.
            const std::size_t af = room - left; // bytes of adaptation field incl. its length byte
            p[3] = static_cast<std::uint8_t>(0x30u | (s.cc & 0x0Fu));
            p[4] = static_cast<std::uint8_t>(af - 1);
            if (af > 1) {
                p[5] = 0x00;
                std::memset(p + 6, 0xFF, af - 2);
            }
            o = 4 + af;
        } else {
            p[3] = static_cast<std::uint8_t>(0x10u | (s.cc & 0x0Fu));
        }
        s.cc = static_cast<std::uint8_t>((s.cc + 1) & 0x0F);
        std::size_t n = 188 - o;
        for (std::size_t i = 0; i < n; ++i, ++done)
            p[o + i] = done < hn ? head[done] : payload[done - hn];
        s.queue.push_back(pk);
        first = false;
    }
}

void AtscMux::push_video(std::size_t ch, std::span<const std::uint8_t> picture, std::int64_t pts, std::int64_t dts) {
    if (ch >= first_stream_.size() || picture.empty())
        return;
    const std::int64_t d = to_mux(dts), p = to_mux(pts);
    enqueue_pes(streams_[first_stream_[ch]], picture, p, d, p != d);
    ++stats_.video_pictures;
}

void AtscMux::push_audio(std::size_t ch, std::size_t stream, std::span<const std::uint8_t> frame, std::int64_t pts) {
    if (ch >= first_stream_.size() || stream >= opt_.channels[ch].audio.size() || frame.empty())
        return;
    const std::int64_t p = to_mux(pts);
    enqueue_pes(streams_[first_stream_[ch] + 1 + stream], frame, p, p, false);
    ++stats_.audio_frames;
}

void AtscMux::write_packet(std::uint8_t* p) {
    const std::int64_t now = now_27m();

    // 1. A table that is due. Tables on one PID never interleave mid-repetition.
    Table* due = nullptr;
    for (Table& t : tables_) {
        if (t.at > 0) { // already sending: finish it first
            due = &t;
            break;
        }
    }
    if (!due) {
        for (Table& t : tables_) {
            if (t.next_27m > now || t.packets.empty())
                continue;
            if (!due || t.next_27m < due->next_27m)
                due = &t;
        }
        if (due && due->kind == Kind::Stt) {
            const Bytes stt = make_stt(utc());
            set_packets(*due, std::span(&stt, 1));
        }
        if (due && (due->kind == Kind::Mgt || due->kind == Kind::Eit))
            rebuild_eits(utc());
    }
    if (due) {
        std::memcpy(p, due->packets.data() + due->at * 188, 188);
        std::uint8_t& cc = pid_cc(due->pid);
        p[3] = static_cast<std::uint8_t>((p[3] & 0xF0u) | cc);
        cc = static_cast<std::uint8_t>((cc + 1) & 0x0F);
        if (++due->at * 188 >= due->packets.size()) {
            due->at = 0;
            due->next_27m = std::max(due->next_27m + due->period_27m, now);
        }
        ++stats_.table_packets;
        return;
    }

    // 2. The clock, on the first channel's PCR PID, as an adaptation-only packet.
    if (started_ && !opt_.channels.empty() && now >= next_pcr_27m_) {
        const std::uint16_t pid = opt_.channels.front().pcr_pid;
        p[0] = 0x47;
        p[1] = static_cast<std::uint8_t>((pid >> 8) & 0x1F);
        p[2] = static_cast<std::uint8_t>(pid);
        // No payload, so the counter repeats the last one sent on this PID.
        std::uint8_t cc = 0x0F;
        for (const Stream& s : streams_)
            if (s.pid == pid)
                cc = s.sent_cc;
        p[3] = static_cast<std::uint8_t>(0x20u | cc);
        p[4] = 183;
        p[5] = 0x10; // PCR flag
        const std::int64_t pcr = now % (kWrap33 * 300);
        const std::int64_t base = pcr / 300, ext = pcr % 300;
        p[6] = static_cast<std::uint8_t>(base >> 25);
        p[7] = static_cast<std::uint8_t>(base >> 17);
        p[8] = static_cast<std::uint8_t>(base >> 9);
        p[9] = static_cast<std::uint8_t>(base >> 1);
        p[10] = static_cast<std::uint8_t>(((base & 1) << 7) | 0x7E | ((ext >> 8) & 1));
        p[11] = static_cast<std::uint8_t>(ext);
        std::memset(p + 12, 0xFF, 188 - 12);
        next_pcr_27m_ = now + kPcrPeriod;
        return;
    }

    // 3. The waiting packet with the earliest deadline that may go now.
    Stream* best = nullptr;
    const std::int64_t ahead = opt_.max_ahead_90k * 300;
    for (Stream& s : streams_) {
        if (s.queue.empty() || s.queue.front().deadline_27m - ahead > now)
            continue;
        if (!best || s.queue.front().deadline_27m < best->queue.front().deadline_27m)
            best = &s;
    }
    if (best) {
        const Pkt& pk = best->queue.front();
        std::memcpy(p, pk.bytes.data(), 188);
        if (pk.deadline_27m < now)
            ++stats_.late_packets;
        best->sent_cc = pk.bytes[3] & 0x0Fu;
        best->queue.pop_front();
        return;
    }

    // 4. Nothing to send: a null packet keeps the rate.
    p[0] = 0x47;
    p[1] = 0x1F;
    p[2] = 0xFF;
    p[3] = 0x10;
    std::memset(p + 4, 0xFF, 184);
    ++stats_.null_packets;
}

void AtscMux::produce(std::size_t count, std::vector<std::uint8_t>& out) {
    const std::size_t base = out.size();
    out.resize(base + count * 188);
    for (std::size_t i = 0; i < count; ++i) {
        write_packet(out.data() + base + i * 188);
        ++slot_;
        ++stats_.packets;
    }
}

} // namespace playplay::atsc
