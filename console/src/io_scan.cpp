// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Finding devices (sysfs and /proc), picture conversion, MIDI parsing and
// binding arguments. Nothing here keeps a device open.
#include "playplay/console/io.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <linux/videodev2.h>
#include <sstream>
#include <sys/ioctl.h>
#include <unistd.h>

namespace playplay::console {

namespace {

std::string read_file(const std::string& path) {
    std::ifstream f(path);
    if (!f)
        return {};
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
        s.pop_back();
    std::size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i])))
        ++i;
    return s.substr(i);
}

std::vector<std::string> list_dir(const std::string& path, const char* prefix) {
    std::vector<std::string> out;
    if (DIR* d = opendir(path.c_str())) {
        const std::size_t pl = std::strlen(prefix);
        while (dirent* e = readdir(d))
            if (std::strncmp(e->d_name, prefix, pl) == 0)
                out.emplace_back(e->d_name);
        closedir(d);
    }
    // video2 before video10.
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
        return a.size() != b.size() ? a.size() < b.size() : a < b;
    });
    return out;
}

int xioctl(int fd, unsigned long req, void* arg) {
    int r;
    do
        r = ioctl(fd, req, arg);
    while (r < 0 && errno == EINTR);
    return r;
}

// The USB port a sysfs device path sits on: ".../usb1/1-2/1-2:1.0/video4linux"
// gives "usb-1-2". Empty when it isn't on USB.
std::string usb_port(const std::string& real) {
    std::string port;
    std::size_t pos = 0;
    while (pos < real.size()) {
        std::size_t next = real.find('/', pos);
        if (next == std::string::npos)
            next = real.size();
        const std::string part = real.substr(pos, next - pos);
        // "1-2" or "1-2.3": digits, a dash, digits and dots; no colon.
        if (!part.empty() && std::isdigit(static_cast<unsigned char>(part[0])) && part.find('-') != std::string::npos &&
            part.find(':') == std::string::npos)
            port = part;
        pos = next + 1;
    }
    return port.empty() ? std::string() : "usb-" + port;
}

// A bitmap line from /proc/bus/input/devices: hex words, the highest first.
struct Bits {
    std::vector<unsigned long long> w; // w[0] holds bits 0..63
    bool has(unsigned b) const {
        const std::size_t i = b / 64;
        return i < w.size() && ((w[i] >> (b % 64)) & 1ull);
    }
    bool any() const {
        for (auto x : w)
            if (x)
                return true;
        return false;
    }
    std::size_t count(unsigned from, unsigned to) const {
        std::size_t n = 0;
        for (unsigned b = from; b < to; ++b)
            n += has(b);
        return n;
    }
};

Bits parse_bits(const std::string& s) {
    Bits b;
    std::istringstream in(s);
    std::string word;
    std::vector<unsigned long long> words;
    while (in >> word)
        words.push_back(std::strtoull(word.c_str(), nullptr, 16));
    b.w.assign(words.rbegin(), words.rend());
    return b;
}

// Kernel input codes used to tell devices apart.
constexpr unsigned kKey1 = 2, kKeyA = 30, kKeySpace = 57, kKeyKp0 = 82;
constexpr unsigned kBtnLeft = 0x110, kBtnJoystick = 0x120, kBtnGamepad = 0x130, kBtnToolPen = 0x140, kBtnTouch = 0x14a;
constexpr unsigned kRelX = 0, kRelY = 1, kRelDial = 7, kRelWheel = 8;
constexpr unsigned kAbsMtX = 0x35;

InputKind classify(const std::string& name, std::uint16_t vendor, const Bits& ev, const Bits& key, const Bits& rel,
                   const Bits& abs) {
    std::string low = name;
    for (char& c : low)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    if (vendor == 0x0b33 || low.find("shuttle") != std::string::npos || low.find("jog") != std::string::npos)
        return InputKind::Jog;
    if (vendor == 0x05f3 || low.find("x-keys") != std::string::npos || low.find("xkeys") != std::string::npos)
        return InputKind::Keypad;
    if (key.has(kBtnGamepad) || key.has(kBtnJoystick))
        return InputKind::Gamepad;
    if (key.has(kBtnToolPen))
        return InputKind::Tablet;
    if (abs.has(kAbsMtX) || key.has(kBtnTouch))
        return InputKind::Touch;
    if (key.has(kKeyA) && key.has(kKeySpace) && key.has(kKey1))
        return InputKind::Keyboard;
    if (rel.has(kRelX) && rel.has(kRelY) && key.has(kBtnLeft))
        return InputKind::Mouse;
    if ((rel.has(kRelDial) || rel.has(kRelWheel)) && !rel.has(kRelX))
        return InputKind::Jog;
    // Number-pad keys, or a handful of ordinary keys (media keys alone are not a keypad).
    if (key.count(kKeyKp0 - 11, kKeyKp0 + 2) > 0 || key.count(kKey1, kKeyKp0 + 2) >= 4)
        return InputKind::Keypad;
    (void)ev;
    return InputKind::Other;
}

} // namespace

const char* to_string(InputKind k) noexcept {
    switch (k) {
    case InputKind::Keyboard: return "keyboard";
    case InputKind::Mouse: return "mouse";
    case InputKind::Touch: return "touch screen";
    case InputKind::Tablet: return "pen tablet";
    case InputKind::Gamepad: return "gamepad";
    case InputKind::Jog: return "jog wheel";
    case InputKind::Keypad: return "keypad";
    case InputKind::Midi: return "MIDI controller";
    case InputKind::StreamDeck: return "Stream Deck";
    case InputKind::Other: return "other";
    }
    return "other";
}

std::string device_id(const std::string& name) {
    std::string out;
    bool dash = false;
    for (char c : name) {
        const auto u = static_cast<unsigned char>(c);
        if (std::isalnum(u)) {
            if (dash && !out.empty())
                out += '-';
            out += char(std::tolower(u));
            dash = false;
        } else {
            dash = true;
        }
    }
    if (out.size() > 48)
        out.resize(48);
    return out.empty() ? "device" : out;
}

std::uint32_t fourcc(const char (&s)[5]) noexcept {
    return std::uint32_t(std::uint8_t(s[0])) | std::uint32_t(std::uint8_t(s[1])) << 8 |
           std::uint32_t(std::uint8_t(s[2])) << 16 | std::uint32_t(std::uint8_t(s[3])) << 24;
}

std::string fourcc_text(std::uint32_t f) {
    std::string s;
    for (int i = 0; i < 4; ++i) {
        const char c = char((f >> (8 * i)) & 0xff);
        if (c != ' ')
            s += std::isprint(static_cast<unsigned char>(c)) ? c : '?';
    }
    return s;
}

std::vector<VideoDevice> scan_video(const ScanRoots& r, bool query) {
    std::vector<VideoDevice> out;
    const std::string base = r.sys + "/class/video4linux";
    for (const std::string& n : list_dir(base, "video")) {
        VideoDevice d;
        d.node = r.dev + "/" + n;
        d.name = trim(read_file(base + "/" + n + "/name"));
        const std::string idx = trim(read_file(base + "/" + n + "/index"));
        char real[4096];
        const std::string link = base + "/" + n + "/device";
        std::string port;
        if (::realpath(link.c_str(), real))
            port = usb_port(real);
        bool asked = false;
        if (query) {
            const int fd = ::open(d.node.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if (fd >= 0) {
                v4l2_capability cap{};
                if (xioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
                    asked = true;
                    const std::uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
                    d.capture = (caps & V4L2_CAP_VIDEO_CAPTURE) && (caps & V4L2_CAP_STREAMING);
                    d.driver = reinterpret_cast<const char*>(cap.driver);
                    if (d.name.empty())
                        d.name = reinterpret_cast<const char*>(cap.card);
                    if (port.empty() && std::strncmp(reinterpret_cast<const char*>(cap.bus_info), "usb-", 4) == 0)
                        port = reinterpret_cast<const char*>(cap.bus_info);
                    for (std::uint32_t i = 0; d.capture && i < 64; ++i) {
                        v4l2_fmtdesc fd_{};
                        fd_.index = i;
                        fd_.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
                        if (xioctl(fd, VIDIOC_ENUM_FMT, &fd_) != 0)
                            break;
                        d.formats.push_back(fourcc_text(fd_.pixelformat));
                    }
                }
                ::close(fd);
            }
        }
        if (!asked)
            d.capture = idx.empty() || idx == "0";
        if (d.name.empty())
            d.name = n;
        // The console's own virtual cameras: what it writes there isn't a camera
        // to take back in (that would show its own output inside itself).
        if (d.name.rfind("PlayPlay Out", 0) == 0)
            d.capture = false;
        d.id = port.empty() ? device_id(d.name) : port;
        out.push_back(std::move(d));
    }
    // Two devices on no USB port with the same name: tell them apart.
    std::map<std::string, int> seen;
    for (auto& d : out)
        if (d.capture && seen[d.id]++ > 0)
            d.id += "-" + std::to_string(seen[d.id]);
    return out;
}

std::vector<AudioDevice> scan_audio(const ScanRoots& r) {
    // /proc/asound/cards: " 1 [Device ]: USB-Audio - Long Name"
    std::map<int, std::string> card_names;
    std::istringstream cards(read_file(r.proc + "/asound/cards"));
    std::string line;
    while (std::getline(cards, line)) {
        int n = -1;
        if (std::sscanf(line.c_str(), " %d [", &n) == 1 && line.find("]:") != std::string::npos) {
            std::string rest = line.substr(line.find("]:") + 2);
            const auto dash = rest.find(" - ");
            card_names[n] = trim(dash == std::string::npos ? rest : rest.substr(dash + 3));
        }
    }
    // /proc/asound/pcm: "01-00: USB Audio : USB Audio : playback 1 : capture 1"
    std::vector<AudioDevice> out;
    std::istringstream pcm(read_file(r.proc + "/asound/pcm"));
    while (std::getline(pcm, line)) {
        int c = -1, d = -1;
        if (std::sscanf(line.c_str(), "%d-%d:", &c, &d) != 2)
            continue;
        AudioDevice a;
        a.id = "hw:" + std::to_string(c) + "," + std::to_string(d);
        std::vector<std::string> parts;
        std::istringstream ps(line.substr(line.find(':') + 1));
        std::string p;
        while (std::getline(ps, p, ':'))
            parts.push_back(trim(p));
        const std::string pname = parts.empty() ? std::string() : parts[0];
        const std::string cname = card_names.count(c) ? card_names[c] : std::string();
        a.name = cname.empty() ? pname : (pname.empty() || cname.find(pname) != std::string::npos ? cname : cname + " (" + pname + ")");
        for (const auto& q : parts) {
            if (q.rfind("playback", 0) == 0)
                a.playback = true;
            if (q.rfind("capture", 0) == 0)
                a.capture = true;
        }
        out.push_back(std::move(a));
    }
    return out;
}

std::vector<InputDevice> parse_proc_input(const std::string& text, const std::string& dev_root) {
    std::vector<InputDevice> out;
    std::istringstream in(text + "\n\n");
    std::string line;
    std::string name, handlers;
    unsigned bus = 0, vendor = 0, product = 0;
    Bits ev, key, rel, abs;
    auto flush = [&]() {
        std::string event;
        std::istringstream hs(handlers);
        std::string h;
        while (hs >> h)
            if (h.rfind("event", 0) == 0)
                event = h;
        if (!event.empty() && !name.empty()) {
            InputDevice d;
            d.name = name;
            d.node = dev_root + "/input/" + event;
            d.vendor = std::uint16_t(vendor);
            d.product = std::uint16_t(product);
            d.kind = classify(name, d.vendor, ev, key, rel, abs);
            const bool host = bus == 0x19 || bus == 0x10 || bus == 0;
            if (!(host && d.kind == InputKind::Other))
                out.push_back(std::move(d));
        }
        name.clear();
        handlers.clear();
        bus = vendor = product = 0;
        ev = key = rel = abs = Bits{};
    };
    while (std::getline(in, line)) {
        if (line.empty()) {
            flush();
            continue;
        }
        if (line.rfind("I:", 0) == 0) {
            std::sscanf(line.c_str(), "I: Bus=%x Vendor=%x Product=%x", &bus, &vendor, &product);
        } else if (line.rfind("N: Name=", 0) == 0) {
            name = line.substr(8);
            if (name.size() >= 2 && name.front() == '"' && name.back() == '"')
                name = name.substr(1, name.size() - 2);
        } else if (line.rfind("H: Handlers=", 0) == 0) {
            handlers = line.substr(12);
        } else if (line.rfind("B: EV=", 0) == 0) {
            ev = parse_bits(line.substr(6));
        } else if (line.rfind("B: KEY=", 0) == 0) {
            key = parse_bits(line.substr(7));
        } else if (line.rfind("B: REL=", 0) == 0) {
            rel = parse_bits(line.substr(7));
        } else if (line.rfind("B: ABS=", 0) == 0) {
            abs = parse_bits(line.substr(7));
        }
    }
    // Ids: the name, numbered when two devices share it.
    std::map<std::string, int> seen;
    for (auto& d : out) {
        d.id = device_id(d.name);
        const int k = seen[d.id]++;
        if (k > 0)
            d.id += "-" + std::to_string(k + 1);
    }
    return out;
}

std::vector<InputDevice> scan_inputs(const ScanRoots& r) {
    auto out = parse_proc_input(read_file(r.proc + "/bus/input/devices"), r.dev);
    // MIDI ports: /dev/snd/midiC1D0, named after their sound card.
    std::map<int, std::string> card_names;
    std::istringstream cards(read_file(r.proc + "/asound/cards"));
    std::string line;
    while (std::getline(cards, line)) {
        int n = -1;
        if (std::sscanf(line.c_str(), " %d [", &n) == 1 && line.find("]:") != std::string::npos) {
            std::string rest = line.substr(line.find("]:") + 2);
            const auto dash = rest.find(" - ");
            card_names[n] = trim(dash == std::string::npos ? rest : rest.substr(dash + 3));
        }
    }
    for (const std::string& n : list_dir(r.dev + "/snd", "midiC")) {
        int c = -1, d = -1;
        if (std::sscanf(n.c_str(), "midiC%dD%d", &c, &d) != 2)
            continue;
        InputDevice m;
        m.kind = InputKind::Midi;
        m.node = r.dev + "/snd/" + n;
        m.name = card_names.count(c) ? card_names[c] : "MIDI " + std::to_string(c);
        if (d > 0)
            m.name += " port " + std::to_string(d + 1);
        m.id = "midi-" + device_id(m.name);
        out.push_back(std::move(m));
    }
    // Stream Decks: hidraw devices from Elgato (0fd9).
    for (const std::string& n : list_dir(r.sys + "/class/hidraw", "hidraw")) {
        const std::string ue = read_file(r.sys + "/class/hidraw/" + n + "/device/uevent");
        unsigned bus = 0, vendor = 0, product = 0;
        std::string hid_name;
        std::istringstream us(ue);
        while (std::getline(us, line)) {
            if (line.rfind("HID_ID=", 0) == 0)
                std::sscanf(line.c_str() + 7, "%x:%x:%x", &bus, &vendor, &product);
            else if (line.rfind("HID_NAME=", 0) == 0)
                hid_name = trim(line.substr(9));
        }
        if (vendor != 0x0fd9)
            continue;
        InputDevice s;
        s.kind = InputKind::StreamDeck;
        s.node = r.dev + "/" + n;
        s.vendor = std::uint16_t(vendor);
        s.product = std::uint16_t(product);
        s.name = hid_name.empty() ? "Stream Deck" : hid_name;
        s.id = "deck-" + device_id(s.name);
        out.push_back(std::move(s));
    }
    std::map<std::string, int> seen;
    for (auto& d : out) {
        if (d.kind != InputKind::Midi && d.kind != InputKind::StreamDeck)
            continue;
        const int k = seen[d.id]++;
        if (k > 0)
            d.id += "-" + std::to_string(k + 1);
    }
    return out;
}

Devices scan_devices(const ScanRoots& r, bool query) {
    Devices d;
    d.video = scan_video(r, query);
    d.audio = scan_audio(r);
    d.inputs = scan_inputs(r);
    return d;
}

// ------------------------------------------------------------ conversion

bool convert_to_uyvy(const std::uint8_t* src, std::size_t bytes, const CaptureFormat& f, Frame& dst) noexcept {
    const std::uint32_t sw = f.width, sh = f.height;
    const std::uint32_t dw = dst.desc.width & ~1u, dh = dst.desc.height;
    if (!src || !dst.data || sw < 2 || sh < 1 || dw < 2 || dh < 1 || dst.desc.format != core::PixelFormat::UYVY)
        return false;
    const bool yuyv = f.fourcc == fourcc("YUYV"), uyvy = f.fourcc == fourcc("UYVY"), nv12 = f.fourcc == fourcc("NV12");
    if (!yuyv && !uyvy && !nv12)
        return false;
    const std::uint32_t stride = f.stride ? f.stride : (nv12 ? sw : sw * 2);
    const std::size_t need = nv12 ? std::size_t(stride) * sh + std::size_t(stride) * ((sh + 1) / 2)
                                  : std::size_t(stride) * sh;
    if (bytes < need)
        return false;

    // Fit, keeping the shape.
    std::uint32_t fw = dw, fh = dh;
    if (std::uint64_t(sw) * dh > std::uint64_t(dw) * sh)
        fh = std::uint32_t(std::uint64_t(dw) * sh / sw);
    else
        fw = std::uint32_t(std::uint64_t(dh) * sw / sh) & ~1u;
    fw = std::max(2u, fw);
    fh = std::max(1u, fh);
    const std::uint32_t x0 = ((dw - fw) / 2) & ~1u, y0 = (dh - fh) / 2;
    auto* out = reinterpret_cast<std::uint8_t*>(dst.data);
    const std::uint32_t ds = dst.stride;
    if (fw != dw || fh != dh)
        for (std::uint32_t y = 0; y < dh; ++y) {
            std::uint8_t* row = out + std::size_t(y) * ds;
            for (std::uint32_t x = 0; x < dw; x += 2) {
                row[x * 2 + 0] = 128;
                row[x * 2 + 1] = 16;
                row[x * 2 + 2] = 128;
                row[x * 2 + 3] = 16;
            }
        }

    // The same size and layout: rows straight across.
    if (uyvy && sw == fw && sh == fh) {
        for (std::uint32_t y = 0; y < fh; ++y)
            std::memcpy(out + std::size_t(y + y0) * ds + x0 * 2, src + std::size_t(y) * stride, std::size_t(fw) * 2);
        return true;
    }

    for (std::uint32_t y = 0; y < fh; ++y) {
        const std::uint32_t sy = std::uint32_t(std::uint64_t(y) * sh / fh);
        std::uint8_t* o = out + std::size_t(y + y0) * ds + std::size_t(x0) * 2;
        const std::uint8_t* row = src + std::size_t(sy) * stride;
        const std::uint8_t* uv = nv12 ? src + std::size_t(stride) * sh + std::size_t(sy / 2) * stride : nullptr;
        for (std::uint32_t x = 0; x < fw; x += 2) {
            const std::uint32_t sx0 = std::uint32_t(std::uint64_t(x) * sw / fw);
            const std::uint32_t sx1 = std::min(sw - 1, std::uint32_t(std::uint64_t(x + 1) * sw / fw));
            const std::uint32_t pair = sx0 & ~1u;
            std::uint8_t y0v, y1v, u, v;
            if (yuyv) {
                y0v = row[sx0 * 2];
                y1v = row[sx1 * 2];
                u = row[pair * 2 + 1];
                v = row[pair * 2 + 3];
            } else if (uyvy) {
                y0v = row[sx0 * 2 + 1];
                y1v = row[sx1 * 2 + 1];
                u = row[pair * 2];
                v = row[pair * 2 + 2];
            } else {
                y0v = row[sx0];
                y1v = row[sx1];
                u = uv[pair];
                v = uv[pair + 1];
            }
            o[x * 2 + 0] = u;
            o[x * 2 + 1] = y0v;
            o[x * 2 + 2] = v;
            o[x * 2 + 3] = y1v;
        }
    }
    return true;
}

// ------------------------------------------------------------------ MIDI

std::vector<MidiParser::Event> MidiParser::feed(const std::uint8_t* p, std::size_t n) {
    std::vector<Event> out;
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint8_t b = p[i];
        if (b >= 0xf8)
            continue; // real-time bytes can come anywhere
        if (b & 0x80) {
            // System messages end running status; we keep none of them.
            status_ = b < 0xf0 ? b : 0;
            have_ = 0;
            continue;
        }
        if (!status_)
            continue;
        const std::uint8_t kind = status_ & 0xf0;
        const int len = (kind == 0xc0 || kind == 0xd0) ? 1 : 2;
        data_[have_++] = b;
        if (have_ < len)
            continue;
        have_ = 0;
        Event e;
        e.channel = (status_ & 0x0f) + 1;
        if (kind == 0x90 && data_[1] > 0) {
            e.note = true;
            e.number = data_[0];
            e.value = data_[1];
            out.push_back(e);
        } else if (kind == 0xb0) {
            e.number = data_[0];
            e.value = data_[1];
            out.push_back(e);
        }
    }
    return out;
}

// --------------------------------------------------------------- bindings

bool binding_uses_value(const std::string& args) { return args.find("\"$value\"") != std::string::npos; }

std::string bind_args(const std::string& args, int value) {
    std::string out = args;
    const std::string pat = "\"$value\"";
    const std::string num = std::to_string(value);
    for (std::size_t pos = out.find(pat); pos != std::string::npos; pos = out.find(pat, pos + num.size()))
        out.replace(pos, pat.size(), num);
    return out;
}

std::string drm_connector_name(std::uint32_t type, std::uint32_t type_id) {
    // The kernel's own names (drm_connector_enum_list), by DRM_MODE_CONNECTOR_*.
    static const char* const names[] = {"Unknown",   "VGA",  "DVI-I", "DVI-D",   "DVI-A",  "Composite", "SVIDEO",
                                        "LVDS",      "Component", "DIN", "DP", "HDMI-A", "HDMI-B", "TV",
                                        "eDP",       "Virtual",   "DSI", "DPI", "Writeback", "SPI", "USB"};
    const char* n = type < sizeof names / sizeof names[0] ? names[type] : "Unknown";
    return std::string(n) + "-" + std::to_string(type_id);
}

int pick_crtc(const std::vector<std::uint32_t>& possible, std::uint32_t used) noexcept {
    for (std::uint32_t mask : possible)
        for (int c = 0; c < 32; ++c)
            if ((mask >> c & 1u) && !(used >> c & 1u))
                return c;
    return -1;
}

const std::vector<std::string>& output_kinds() {
    static const std::vector<std::string> k = {"udp", "file", "srt", "rtmp", "ndi", "display", "virtual"};
    return k;
}

} // namespace playplay::console
