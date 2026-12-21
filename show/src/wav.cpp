// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// WAV reading and Broadcast WAV writing: see wav.hpp.
#include "playplay/show/wav.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace playplay::show {

namespace {

std::uint32_t le32(const unsigned char* p) {
    return std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8 | std::uint32_t(p[2]) << 16 | std::uint32_t(p[3]) << 24;
}
std::uint16_t le16(const unsigned char* p) { return std::uint16_t(p[0] | p[1] << 8); }

void put32(unsigned char* p, std::uint32_t v) {
    p[0] = static_cast<unsigned char>(v);
    p[1] = static_cast<unsigned char>(v >> 8);
    p[2] = static_cast<unsigned char>(v >> 16);
    p[3] = static_cast<unsigned char>(v >> 24);
}
void put16(unsigned char* p, std::uint16_t v) {
    p[0] = static_cast<unsigned char>(v);
    p[1] = static_cast<unsigned char>(v >> 8);
}

bool fail(std::string* e, std::string why) {
    if (e)
        *e = std::move(why);
    return false;
}

constexpr std::size_t kBextSize = 602;
// The largest data chunk a plain RIFF file can hold, less room for the header.
constexpr std::uint64_t kMaxData = 0xFFFFFFFFull - 1024;

} // namespace

std::optional<WavClip> read_wav(const std::string& path, std::string* error) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        fail(error, "can't open " + path);
        return std::nullopt;
    }
    std::vector<unsigned char> d;
    unsigned char chunk[65536];
    for (std::size_t n; (n = std::fread(chunk, 1, sizeof chunk, f)) > 0;) {
        d.insert(d.end(), chunk, chunk + n);
        if (d.size() > (std::size_t(1) << 31)) {
            std::fclose(f);
            fail(error, path + " is too big to load as a clip");
            return std::nullopt;
        }
    }
    std::fclose(f);
    if (d.size() < 12 || std::memcmp(d.data(), "RIFF", 4) != 0 || std::memcmp(d.data() + 8, "WAVE", 4) != 0) {
        fail(error, path + " isn't a WAV file");
        return std::nullopt;
    }
    int format = 0, channels = 0, rate = 0, bits = 0;
    const unsigned char* data = nullptr;
    std::size_t data_len = 0;
    for (std::size_t at = 12; at + 8 <= d.size();) {
        const std::uint32_t len = le32(d.data() + at + 4);
        const unsigned char* body = d.data() + at + 8;
        const std::size_t room = d.size() - (at + 8);
        if (std::memcmp(d.data() + at, "fmt ", 4) == 0 && len >= 16 && room >= 16) {
            format = le16(body);
            channels = le16(body + 2);
            rate = int(le32(body + 4));
            bits = le16(body + 14);
            if (format == 0xFFFE && len >= 40 && room >= 40)
                format = le16(body + 24); // WAVE_FORMAT_EXTENSIBLE: the sub-format's first two bytes
        } else if (std::memcmp(d.data() + at, "data", 4) == 0) {
            data = body;
            data_len = std::min<std::size_t>(len, room); // a cut-off file: what is there
            break;
        }
        at += 8 + std::size_t(len) + (len & 1);
    }
    const bool pcm = format == 1 && (bits == 16 || bits == 24 || bits == 32);
    const bool flt = format == 3 && bits == 32;
    if (!data || channels < 1 || channels > 8 || rate < 8000 || rate > 192000 || (!pcm && !flt)) {
        fail(error, path + " isn't a WAV this can read (PCM 16, 24 or 32-bit, or 32-bit float)");
        return std::nullopt;
    }
    WavClip c;
    c.rate = rate;
    c.channels = channels;
    const std::size_t bps = std::size_t(bits / 8);
    const std::size_t n = data_len / bps / std::size_t(channels) * std::size_t(channels);
    c.samples.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char* p = data + i * bps;
        float v = 0;
        if (flt) {
            std::uint32_t u = le32(p);
            std::memcpy(&v, &u, 4);
        } else if (bits == 16) {
            v = float(std::int16_t(le16(p))) / 32768.0f;
        } else if (bits == 24) {
            std::int32_t s = std::int32_t(std::uint32_t(p[0]) << 8 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 24);
            v = float(s >> 8) / 8388608.0f;
        } else {
            v = float(double(std::int32_t(le32(p))) / 2147483648.0);
        }
        c.samples[i] = v;
    }
    return c;
}

WavWriter::~WavWriter() { close(); }

bool WavWriter::open(const std::string& path, int rate, int channels, std::uint64_t time_ref,
                     const std::string& description, std::string* error) {
    close();
    if (channels < 1 || channels > 8 || rate < 8000)
        return fail(error, "a stem needs 1 to 8 channels and a real sample rate");
    f_ = std::fopen(path.c_str(), "wbx"); // never write over an existing stem
    if (!f_)
        return fail(error, "can't make " + path + " (it may already be there)");
    path_ = path;
    channels_ = channels;
    frames_ = since_flush_ = 0;
    std::vector<unsigned char> h(12 + 8 + kBextSize + 8 + 16 + 8, 0);
    unsigned char* p = h.data();
    std::memcpy(p, "RIFF", 4);
    riff_size_at_ = 4;
    std::memcpy(p + 8, "WAVE", 4);
    p += 12;
    std::memcpy(p, "bext", 4);
    put32(p + 4, std::uint32_t(kBextSize));
    unsigned char* b = p + 8;
    std::memcpy(b, description.data(), std::min<std::size_t>(description.size(), 256));
    const char* origin = "PlayPlay OS";
    std::memcpy(b + 256, origin, std::strlen(origin));
    put32(b + 256 + 32 + 32 + 10 + 8, std::uint32_t(time_ref & 0xFFFFFFFFu));
    put32(b + 256 + 32 + 32 + 10 + 8 + 4, std::uint32_t(time_ref >> 32));
    put16(b + 256 + 32 + 32 + 10 + 8 + 8, 1); // bext version 1
    p += 8 + kBextSize;
    std::memcpy(p, "fmt ", 4);
    put32(p + 4, 16);
    put16(p + 8, 1); // PCM
    put16(p + 10, std::uint16_t(channels));
    put32(p + 12, std::uint32_t(rate));
    put32(p + 16, std::uint32_t(rate * channels * 3));
    put16(p + 20, std::uint16_t(channels * 3));
    put16(p + 22, 24);
    p += 8 + 16;
    std::memcpy(p, "data", 4);
    data_size_at_ = long(p - h.data()) + 4;
    if (std::fwrite(h.data(), 1, h.size(), f_) != h.size()) {
        std::fclose(f_);
        f_ = nullptr;
        return fail(error, "can't write " + path);
    }
    return patch_header();
}

bool WavWriter::write(const float* frames, std::size_t n) {
    if (!f_)
        return false;
    const std::uint64_t bytes_per = std::uint64_t(channels_) * 3;
    if ((frames_ + n) * bytes_per > kMaxData)
        return false; // full: the recorder starts the next file
    const std::size_t count = n * std::size_t(channels_);
    buf_.resize(count * 3);
    for (std::size_t i = 0; i < count; ++i) {
        const float v = std::clamp(frames[i], -1.0f, 1.0f);
        const std::int32_t s = std::clamp<std::int32_t>(std::int32_t(std::lround(double(v) * 8388608.0)), -8388608, 8388607);
        buf_[i * 3] = static_cast<unsigned char>(s);
        buf_[i * 3 + 1] = static_cast<unsigned char>(s >> 8);
        buf_[i * 3 + 2] = static_cast<unsigned char>(s >> 16);
    }
    if (std::fwrite(buf_.data(), 1, buf_.size(), f_) != buf_.size())
        return false;
    frames_ += n;
    since_flush_ += n;
    if (since_flush_ >= flush_frames) {
        since_flush_ = 0;
        return patch_header();
    }
    return true;
}

bool WavWriter::patch_header() {
    const std::uint64_t data = frames_ * std::uint64_t(channels_) * 3;
    const long end = std::ftell(f_);
    unsigned char v[4];
    put32(v, std::uint32_t(data));
    bool ok = std::fseek(f_, data_size_at_, SEEK_SET) == 0 && std::fwrite(v, 1, 4, f_) == 4;
    put32(v, std::uint32_t(std::uint64_t(data_size_at_) + 4 + data - 8));
    ok = ok && std::fseek(f_, riff_size_at_, SEEK_SET) == 0 && std::fwrite(v, 1, 4, f_) == 4;
    ok = ok && std::fseek(f_, end, SEEK_SET) == 0 && std::fflush(f_) == 0;
    return ok;
}

bool WavWriter::close() {
    if (!f_)
        return true;
    bool ok = true;
    if (frames_ * std::uint64_t(channels_) * 3 % 2) { // RIFF chunks are padded to an even size
        const unsigned char z = 0;
        ok = std::fwrite(&z, 1, 1, f_) == 1;
    }
    ok = patch_header() && ok;
    ok = std::fclose(f_) == 0 && ok;
    f_ = nullptr;
    return ok;
}

} // namespace playplay::show
