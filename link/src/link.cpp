// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
#include "playplay/link/link.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <new>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace playplay::link {
namespace {

constexpr std::size_t kPage = 4096;
std::size_t round_up(std::size_t v, std::size_t a) { return (v + a - 1) / a * a; }

std::string errno_text(const char* what) { return std::string(what) + ": " + std::strerror(errno); }

} // namespace

std::int64_t now_ns() noexcept {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return std::int64_t(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

// ---------------------------------------------------------------- receiver

Receiver::Receiver(const Format& f) {
    if (f.slots < 3 || f.slots > kMaxSlots || f.width == 0 || f.height == 0 || f.audio_channels == 0 ||
        f.audio_channels > 16) {
        error_ = "bad link format";
        return;
    }
    desc_ = core::FrameDesc{f.width, f.height, core::PixelFormat::BGRA8};
    desc_.rate = f.rate;
    slots_ = f.slots;
    channels_ = f.audio_channels;
    audio_cap_ = f.audio_capacity;

    const std::uint32_t stride = f.width * 4;
    const std::size_t slot_bytes = round_up(std::size_t(stride) * f.height, kPage);
    const std::size_t slots_off = round_up(sizeof(Header), kPage);
    const std::size_t audio_off = slots_off + slot_bytes * f.slots;
    bytes_ = round_up(audio_off + std::size_t(f.audio_capacity) * f.audio_channels * sizeof(float), kPage);

    fd_ = memfd_create("playplay-link", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd_ < 0) {
        error_ = errno_text("memfd_create");
        return;
    }
    if (ftruncate(fd_, static_cast<off_t>(bytes_)) != 0) {
        error_ = errno_text("ftruncate");
        return;
    }
    // The sender must never be able to shrink the block: that would make the
    // engine fault on air when it touches a slot.
    if (fcntl(fd_, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) != 0) {
        error_ = errno_text("seal");
        return;
    }
    void* m = mmap(nullptr, bytes_, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd_, 0);
    if (m == MAP_FAILED) {
        error_ = errno_text("mmap");
        return;
    }
    base_ = static_cast<std::byte*>(m);
    auto* h = new (base_) Header{};
    h->magic = kMagic;
    h->version = kVersion;
    h->width = f.width;
    h->height = f.height;
    h->stride = stride;
    h->rate_num = static_cast<std::uint32_t>(f.rate.num);
    h->rate_den = static_cast<std::uint32_t>(f.rate.den);
    h->slots = f.slots;
    h->slot_bytes = slot_bytes;
    h->slots_offset = slots_off;
    h->audio_rate = f.audio_rate;
    h->audio_channels = f.audio_channels;
    h->audio_capacity = f.audio_capacity;
    h->audio_offset = audio_off;
    h->total_bytes = bytes_;
    for (std::uint32_t i = 0; i < kMaxSlots; ++i) {
        h->state[i].store(Free, std::memory_order_relaxed);
        h->seq[i].store(0, std::memory_order_relaxed);
    }
    h->latest.store(-1, std::memory_order_relaxed);
    h->heartbeat_ns.store(0, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);

    std::array<std::byte*, kMaxSlots> ptrs{};
    for (std::uint32_t i = 0; i < f.slots; ++i)
        ptrs[i] = slot_ptr_[i] = base_ + slots_off + slot_bytes * i;
    pool_ = std::make_unique<core::FramePool>(desc_, ptrs.data(), f.slots, stride);
    hdr_ = h;
}

Receiver::~Receiver() {
    current_.reset();
    if (hdr_)
        hdr_->stop.store(1, std::memory_order_relaxed);
    pool_.reset(); // asserts nothing downstream still holds a picture
    if (base_)
        munmap(base_, bytes_);
    if (fd_ >= 0)
        close(fd_);
}

bool Receiver::send_fd(int socket) noexcept {
    if (fd_ < 0)
        return false;
    char tag[4] = {'P', 'L', 'N', 'K'};
    iovec iov{tag, sizeof tag};
    alignas(cmsghdr) char ctrl[CMSG_SPACE(sizeof(int))] = {};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctrl;
    msg.msg_controllen = sizeof ctrl;
    cmsghdr* c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    std::memcpy(CMSG_DATA(c), &fd_, sizeof(int));
    return sendmsg(socket, &msg, MSG_NOSIGNAL) == static_cast<ssize_t>(sizeof tag);
}

void Receiver::sweep() noexcept {
    // Give back every slot we took whose picture nothing downstream holds any more.
    for (std::uint32_t i = 0; i < slots_; ++i) {
        if (mine_[i] && pool_->slot_free(i)) {
            mine_[i] = false;
            std::uint32_t expected = Reading;
            hdr_->state[i].compare_exchange_strong(expected, Free, std::memory_order_release,
                                                   std::memory_order_relaxed);
        }
    }
}

bool Receiver::take(const core::Tick& t, core::FrameRef& out) noexcept {
    if (!hdr_) {
        out.reset();
        return false;
    }
    sweep();
    bool fresh = false;
    for (int attempt = 0; attempt < 4; ++attempt) {
        const std::int32_t l = hdr_->latest.load(std::memory_order_acquire);
        if (l < 0)
            break;
        if (static_cast<std::uint32_t>(l) >= slots_) {
            ++stats_.bad_header;
            break;
        }
        const auto s = static_cast<std::uint32_t>(l);
        const std::uint64_t seq = hdr_->seq[s].load(std::memory_order_acquire);
        if (seq <= last_seq_)
            break; // nothing newer than what is on the input
        std::uint32_t expected = Ready;
        if (!hdr_->state[s].compare_exchange_strong(expected, Reading, std::memory_order_acquire,
                                                    std::memory_order_relaxed))
            continue; // the sender moved on; look again
        core::FrameRef f = pool_->acquire_slot(s);
        if (!f) {
            // Still referenced downstream: the sender wrote into a slot we
            // never released. Only a misbehaving sender can cause this.
            ++stats_.bad_header;
            break;
        }
        mine_[s] = true;
        if (last_seq_ && seq > last_seq_ + 1)
            stats_.skipped += seq - last_seq_ - 1;
        last_seq_ = seq;
        f->index = t.index;
        current_ = std::move(f);
        fresh = true;
        ++stats_.pictures;
        break;
    }
    if (!fresh) {
        if (current_)
            ++stats_.repeats;
        else
            ++stats_.empty;
    }
    out = current_;
    return fresh;
}

void Receiver::pull_audio(float* dst, std::uint32_t n) noexcept {
    const std::size_t want = std::size_t(n) * channels_;
    if (!hdr_ || audio_cap_ == 0) {
        std::fill(dst, dst + want, 0.0f);
        return;
    }
    const std::uint64_t w = hdr_->audio_write.load(std::memory_order_acquire);
    std::uint64_t r = audio_read_; // ours, not the shared copy the sender could change
    if (w < r) { // the sender rewound its counter: start again from where it is
        ++stats_.bad_header;
        r = w;
    }
    // Keep at most half the ring queued, so a sender that runs fast cannot
    // build up delay between picture and sound.
    if (w - r > audio_cap_ / 2) {
        r = w - n;
        ++stats_.audio_resyncs;
    }
    const auto* ring = reinterpret_cast<const float*>(base_ + hdr_->audio_offset);
    std::uint32_t got = static_cast<std::uint32_t>(std::min<std::uint64_t>(n, w - r));
    for (std::uint32_t i = 0; i < got; ++i) {
        const std::size_t at = std::size_t((r + i) % audio_cap_) * channels_;
        for (std::uint32_t c = 0; c < channels_; ++c)
            dst[std::size_t(i) * channels_ + c] = ring[at + c];
    }
    if (got < n) {
        ++stats_.audio_underruns;
        std::fill(dst + std::size_t(got) * channels_, dst + want, 0.0f);
    }
    audio_read_ = r + got;
    hdr_->audio_read.store(audio_read_, std::memory_order_release);
}

bool Receiver::alive(std::int64_t now, std::int64_t ns) const noexcept {
    if (!hdr_)
        return false;
    const std::int64_t hb = hdr_->heartbeat_ns.load(std::memory_order_relaxed);
    return hb > 0 && now - hb < ns && now >= hb - ns;
}

void Receiver::request_stop() noexcept {
    if (hdr_)
        hdr_->stop.store(1, std::memory_order_relaxed);
}

std::string Receiver::sender_status() const {
    if (!hdr_)
        return {};
    char buf[sizeof hdr_->status + 1] = {};
    std::memcpy(buf, hdr_->status, sizeof hdr_->status); // the sender may be writing; take a snapshot
    buf[sizeof hdr_->status] = 0;
    std::string s(buf);
    for (char& c : s) // keep it printable: it goes into logs
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) == 0x7f)
            c = '?';
    return s;
}

// ------------------------------------------------------------------ sender

Sender::Sender(int fd) {
    map(fd);
    close(fd);
}

std::unique_ptr<Sender> Sender::connect(const std::string& path, std::string* error) {
    const int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) {
        if (error)
            *error = errno_text("socket");
        return nullptr;
    }
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof addr.sun_path) {
        close(s);
        if (error)
            *error = "socket path too long";
        return nullptr;
    }
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    if (::connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
        if (error)
            *error = errno_text("connect");
        close(s);
        return nullptr;
    }
    char tag[4];
    iovec iov{tag, sizeof tag};
    alignas(cmsghdr) char ctrl[CMSG_SPACE(sizeof(int))] = {};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctrl;
    msg.msg_controllen = sizeof ctrl;
    const ssize_t got = recvmsg(s, &msg, MSG_CMSG_CLOEXEC);
    close(s);
    const cmsghdr* c = CMSG_FIRSTHDR(&msg);
    if (got != sizeof tag || std::memcmp(tag, "PLNK", 4) != 0 || !c || c->cmsg_type != SCM_RIGHTS) {
        if (error)
            *error = "no link descriptor received";
        return nullptr;
    }
    int fd = -1;
    std::memcpy(&fd, CMSG_DATA(c), sizeof fd);
    auto snd = std::make_unique<Sender>(fd);
    if (!snd->ok() && error)
        *error = snd->error();
    return snd;
}

bool Sender::map(int fd) {
    const off_t end = lseek(fd, 0, SEEK_END);
    if (end < static_cast<off_t>(sizeof(Header))) {
        error_ = "link block too small";
        return false;
    }
    void* m = mmap(nullptr, static_cast<std::size_t>(end), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) {
        error_ = errno_text("mmap");
        return false;
    }
    base_ = static_cast<std::byte*>(m);
    bytes_ = static_cast<std::size_t>(end);
    auto* h = reinterpret_cast<Header*>(base_);
    if (h->magic != kMagic || h->version != kVersion || h->total_bytes != bytes_ || h->slots < 3 ||
        h->slots > kMaxSlots ||
        h->slots_offset + h->slot_bytes * h->slots > bytes_ ||
        std::uint64_t(h->stride) * h->height > h->slot_bytes ||
        h->audio_offset + std::uint64_t(h->audio_capacity) * h->audio_channels * sizeof(float) > bytes_) {
        error_ = "not a PlayPlay link block, or a different version";
        return false;
    }
    w_ = h->width;
    h_ = h->height;
    stride_ = h->stride;
    slots_ = h->slots;
    rate_ = core::Rate{h->rate_num, h->rate_den};
    audio_rate_ = h->audio_rate;
    channels_ = h->audio_channels;
    cap_ = h->audio_capacity;
    hdr_ = h;
    return true;
}

Sender::~Sender() {
    if (base_)
        munmap(base_, bytes_);
}

std::uint8_t* Sender::begin_picture() noexcept {
    if (!hdr_)
        return nullptr;
    heartbeat();
    if (writing_ >= 0)
        return reinterpret_cast<std::uint8_t*>(base_ + hdr_->slots_offset + hdr_->slot_bytes * std::uint64_t(writing_));
    for (std::uint32_t i = 0; i < slots_; ++i) {
        std::uint32_t expected = Free;
        if (hdr_->state[i].compare_exchange_strong(expected, Writing, std::memory_order_acquire,
                                                   std::memory_order_relaxed)) {
            writing_ = static_cast<std::int32_t>(i);
            return reinterpret_cast<std::uint8_t*>(base_ + hdr_->slots_offset + hdr_->slot_bytes * i);
        }
    }
    hdr_->pictures_dropped_by_sender.fetch_add(1, std::memory_order_relaxed);
    return nullptr;
}

void Sender::end_picture() noexcept {
    if (!hdr_ || writing_ < 0)
        return;
    const auto s = static_cast<std::uint32_t>(writing_);
    writing_ = -1;
    hdr_->seq[s].store(next_seq_++, std::memory_order_relaxed);
    hdr_->state[s].store(Ready, std::memory_order_release);
    const std::int32_t old = hdr_->latest.exchange(static_cast<std::int32_t>(s), std::memory_order_acq_rel);
    if (old >= 0 && old != static_cast<std::int32_t>(s) && static_cast<std::uint32_t>(old) < slots_) {
        // The older picture was never taken: free its slot. If the engine
        // took it in the meantime this fails, which is right.
        std::uint32_t expected = Ready;
        hdr_->state[static_cast<std::uint32_t>(old)].compare_exchange_strong(
            expected, Free, std::memory_order_acq_rel, std::memory_order_relaxed);
    }
    hdr_->pictures_sent.fetch_add(1, std::memory_order_relaxed);
}

std::uint32_t Sender::push_audio(const float* samples, std::uint32_t frames) noexcept {
    if (!hdr_ || cap_ == 0)
        return 0;
    heartbeat();
    const std::uint64_t w = hdr_->audio_write.load(std::memory_order_relaxed);
    const std::uint64_t r = hdr_->audio_read.load(std::memory_order_acquire);
    const std::uint64_t room = cap_ - std::min<std::uint64_t>(cap_, w - r);
    const auto n = static_cast<std::uint32_t>(std::min<std::uint64_t>(frames, room));
    auto* ring = reinterpret_cast<float*>(base_ + hdr_->audio_offset);
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::size_t at = std::size_t((w + i) % cap_) * channels_;
        for (std::uint32_t c = 0; c < channels_; ++c)
            ring[at + c] = samples[std::size_t(i) * channels_ + c];
    }
    hdr_->audio_write.store(w + n, std::memory_order_release);
    return n;
}

void Sender::heartbeat() noexcept {
    if (hdr_)
        hdr_->heartbeat_ns.store(now_ns(), std::memory_order_relaxed);
}

bool Sender::stop_requested() const noexcept {
    return hdr_ && hdr_->stop.load(std::memory_order_relaxed) != 0;
}

void Sender::set_status(std::uint32_t state, const std::string& text) noexcept {
    if (!hdr_)
        return;
    const std::size_t n = std::min(text.size(), sizeof hdr_->status - 1);
    std::memcpy(hdr_->status, text.data(), n);
    hdr_->status[n] = 0;
    hdr_->sender_state.store(state, std::memory_order_release);
}

} // namespace playplay::link
