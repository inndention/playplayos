// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Inputs and outputs: what is plugged into the box and where program goes.
//
//  - Cameras. USB cameras and capture sticks (V4L2) are found as they are
//    plugged in and land on the switcher's camera sources (CAM 1, CAM 2 ...)
//    with nothing to set up. Each source can also be pinned to one device.
//  - Devices. Video, audio and control devices, listed from sysfs and /proc.
//  - Control surfaces. Gamepads, jog/shuttle wheels, keypads, MIDI
//    controllers and Stream Decks: any button, key, note or knob can be
//    bound to any action in the command layer (actions.hpp). A keyboard can
//    be claimed as a control surface so its keys stop typing.
//  - Outputs. Program as an MPEG transport stream over UDP (unicast or
//    multicast) or recorded to a file.
//
// The scan and the devices run on their own thread; the engine only ever
// takes the newest camera picture, without waiting.
#pragma once

#include "playplay/console/aircheck.hpp"
#include "playplay/core/frame_pool.hpp"
#include "playplay/core/graph.hpp"
#include "playplay/core/mpmc_queue.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace playplay::console {

using core::Frame;
using core::FrameRef;

// ---------------------------------------------------------------- devices

/// Where to look; tests point these at a folder of fake files.
struct ScanRoots {
    std::string sys = "/sys", proc = "/proc", dev = "/dev";
};

struct VideoDevice {
    std::string node;   ///< /dev/video0
    std::string id;     ///< stays the same while it is on the same port, e.g. "usb-1-2"
    std::string name;   ///< what the device calls itself
    std::string driver; ///< e.g. uvcvideo (empty when not asked)
    bool capture = true;
    std::vector<std::string> formats; ///< FOURCCs it offers: YUYV, UYVY, NV12, MJPG ...
};

struct AudioDevice {
    std::string id; ///< ALSA "hw:1,0"
    std::string name;
    bool capture = false, playback = false;
};

enum class InputKind : std::uint8_t { Keyboard, Mouse, Touch, Tablet, Gamepad, Jog, Keypad, Midi, StreamDeck, Other };
const char* to_string(InputKind k) noexcept;

struct InputDevice {
    std::string id;   ///< stable name used by bindings and claims
    std::string name;
    std::string node; ///< /dev/input/eventN, /dev/snd/midiCxDy or /dev/hidrawN
    InputKind kind = InputKind::Other;
    std::uint16_t vendor = 0, product = 0;
};

struct Devices {
    std::vector<VideoDevice> video;
    std::vector<AudioDevice> audio;
    std::vector<InputDevice> inputs;
};

/// Video capture devices. `query` opens each to ask what it is and what it
/// offers; without it (or when it can't be opened) the first node of each
/// device counts as its capture node.
std::vector<VideoDevice> scan_video(const ScanRoots& r = {}, bool query = true);
std::vector<AudioDevice> scan_audio(const ScanRoots& r = {});
std::vector<InputDevice> scan_inputs(const ScanRoots& r = {});
Devices scan_devices(const ScanRoots& r = {}, bool query = true);

/// /proc/bus/input/devices, classified. Host buttons (power, lid, the
/// speaker) are left out.
std::vector<InputDevice> parse_proc_input(const std::string& text, const std::string& dev_root = "/dev");
/// The stable id for a device name: lower case, letters and digits joined by '-'.
std::string device_id(const std::string& name);

// ---------------------------------------------------------------- cameras

/// One captured picture as the device hands it over.
struct CaptureFormat {
    std::uint32_t fourcc = 0; ///< V4L2 pixel format
    std::uint32_t width = 0, height = 0;
    std::uint32_t stride = 0; ///< bytes per row of the first plane
};
std::uint32_t fourcc(const char (&s)[5]) noexcept;
std::string fourcc_text(std::uint32_t f);

/// Scales a YUYV, UYVY or NV12 picture into a UYVY frame, keeping its shape
/// (black bars fill the rest). False for any other format or a short buffer.
bool convert_to_uyvy(const std::uint8_t* src, std::size_t bytes, const CaptureFormat& f, Frame& dst) noexcept;

/// Planar 4:2:0 or 4:2:2 (what an MJPEG decoder hands back), into UYVY the
/// same way.
struct Planes {
    const std::uint8_t *y = nullptr, *u = nullptr, *v = nullptr;
    std::uint32_t ys = 0, us = 0, vs = 0, width = 0, height = 0;
    bool chroma_half_height = false; ///< 4:2:0
};
bool convert_planar_to_uyvy(const Planes& p, Frame& dst) noexcept;

/// Something that hands over camera pictures, on the capture thread.
class Grabber {
  public:
    virtual ~Grabber() = default;
    virtual bool open(std::string* error) = 0;
    /// Waits up to `timeout_ms` for the next picture and writes it into
    /// `dst` (UYVY, the program size). False on a timeout (error empty) or
    /// when the device failed (error set).
    virtual bool grab(Frame& dst, int timeout_ms, std::string* error) = 0;
    /// e.g. "1280x720 YUYV 30 fps"
    virtual std::string describe() const = 0;
};
using GrabberFactory = std::function<std::unique_ptr<Grabber>(const VideoDevice&, const core::FrameDesc&)>;
/// The V4L2 grabber: memory-mapped buffers; YUYV, UYVY and NV12 always,
/// MJPEG when the build has libavcodec.
std::unique_ptr<Grabber> v4l2_grabber(const VideoDevice& d, const core::FrameDesc& want);
/// A moving test pattern, for tests and for showing a camera source works.
std::unique_ptr<Grabber> pattern_grabber(const core::FrameDesc& want, int fps = 30);
bool have_mjpeg() noexcept;

/// A camera source in the frame graph. The capture thread hands it pictures
/// through a lock-free queue; process() takes the newest. With no camera, or
/// none for a second, its output is empty and the switcher shows its slate.
/// It owns the frames the capture thread fills, so pictures it still holds
/// never outlive their memory, whatever is torn down first.
class CameraSource final : public core::Node {
  public:
    CameraSource(std::string name, const core::FrameDesc& video);
    /// Where the capture thread takes frames from.
    core::FramePool& pool() noexcept { return *pool_; }
    void process(const core::Tick& t, const FrameRef* in, std::size_t n, FrameRef& out) noexcept override;
    /// Capture thread: the newest picture. Dropped if the engine is behind.
    void publish(FrameRef f) noexcept;
    void clear() noexcept { clear_.store(true, std::memory_order_release); }
    std::uint64_t taken() const noexcept { return taken_.load(std::memory_order_relaxed); }

  private:
    std::unique_ptr<core::FramePool> pool_; // first: destroyed after the frames below
    core::MpmcQueue<FrameRef> q_;
    FrameRef last_;
    std::int64_t last_ms_ = 0;
    std::atomic<std::int64_t> pushed_ms_{0};
    std::atomic<bool> clear_{false};
    std::atomic<std::uint64_t> taken_{0};
};

struct CameraInfo {
    std::string name;   ///< CAM 1
    std::string want;   ///< "auto", "none" or a device id
    std::string device; ///< the device on it now (id), empty for none
    std::string device_name;
    std::string state;  ///< "no camera", "starting", "live 1280x720 YUYV 30 fps", "failed: why"
    std::uint64_t frames = 0;
};

// ---------------------------------------------------------- control surfaces

/// A button, key, note or knob turning, as a trigger string:
///   key:DEVICE:CODE        evdev key or button
///   abs:DEVICE:CODE:+|-    a hat (d-pad) pushed one way
///   rel:DEVICE:CODE:+|-    a jog wheel or dial turned one step
///   midi:DEVICE:note:CH:N  MIDI note on
///   midi:DEVICE:cc:CH:N    MIDI controller (value 0-127)
///   deck:DEVICE:N          Stream Deck key
///   test:NAME              made by inject() (tests, the API)
struct TriggerEvent {
    std::string trigger;
    std::string device; ///< device name, for the log
    int value = 1;      ///< 1 for a press; a MIDI value or velocity
    bool press = true;  ///< a press (or a controller crossing the middle going up)
};

/// MIDI bytes to note-on and controller events (running status kept).
class MidiParser {
  public:
    struct Event {
        bool note = false; ///< note on (velocity > 0); else controller
        int channel = 0, number = 0, value = 0;
    };
    std::vector<Event> feed(const std::uint8_t* p, std::size_t n);

  private:
    std::uint8_t status_ = 0;
    std::uint8_t data_[2]{};
    int have_ = 0;
};

/// One binding: a trigger runs an action with these arguments. The text
/// "$value" anywhere as an argument's whole value becomes the trigger's
/// value (a fader's position), and the action then runs on every move.
struct Binding {
    std::string trigger;
    std::string action;
    std::string args = "{}"; ///< JSON object
    std::string label;       ///< what it says in the I/O window
};

// ------------------------------------------------------------------ outputs

struct OutputConfig {
    std::string name;
    std::string kind = "udp"; ///< udp, file, ndi, display (srt and rtmp are listed but not built yet)
    /// udp: host:port (multicast fine); file: a file name in Recordings;
    /// ndi: its name; display: a screen's connector (HDMI-A-2), empty = the first spare one
    std::string target;
    int kbps = 6000;
    bool on = false;
    std::string source = "program"; ///< what it carries: program, preview, input:N (a switcher input, from 1) or multiview:N
    // Shaping, for the outputs that copy pictures (ndi, display, virtual):
    std::string size{};             ///< "1920x1080" to stretch to; empty = the source's size
    std::string stretch = "bicubic"; ///< nearest, bilinear, bicubic or lanczos (see out_shape.hpp)
    std::string rate{};             ///< "59.94", "50", "25", n/d...; empty = the source's rate
    std::string retime = "blend";   ///< blend (smooth, frame interpolation) or repeat
};

struct OutputInfo {
    OutputConfig cfg;
    std::string state; ///< "off", "sending", "recording to NAME", "failed: why"
    std::uint64_t bytes = 0;
};
const std::vector<std::string>& output_kinds();
bool output_kind_built(const std::string& kind);

/// What an output can carry, as a code: program, preview, a switcher input
/// (0 for input:1) or a multiviewer layout. kSourceNone when the name isn't one.
inline constexpr int kSourceProgram = -1;
inline constexpr int kSourcePreview = -2;
inline constexpr int kSourceNone = -3;
/// A multiviewer layout's picture ("multiview:N", N from 1 to 16).
inline constexpr int kSourceMultiview(std::uint32_t slot) noexcept { return -99 - static_cast<int>(slot); }
int output_source_code(std::string_view s) noexcept;

/// The pictures outputs can be routed to, read on the engine thread.
struct ProgramSources {
    virtual ~ProgramSources() = default;
    /// The picture for a source code, or null when there is none.
    virtual const FrameRef* frame(int code) const noexcept = 0;
};

/// Screens beside the console's own, for display outputs. The console's
/// screen code provides it; tests use a stand-in. Called from the outputs'
/// own threads.
struct DisplayHeads {
    virtual ~DisplayHeads() = default;
    /// Connected screens the console isn't using, by connector (HDMI-A-2).
    virtual std::vector<std::string> spare() = 0;
    /// Takes a screen; false (with why) when it can't.
    virtual bool open_head(const std::string& name, std::string* error) = 0;
    /// Shows a picture on it, fitted to the screen with its shape kept.
    /// False when the screen is gone or another program has the screens.
    virtual bool show_head(const std::string& name, const core::Frame& picture) = 0;
    virtual void close_head(const std::string& name) = 0;
};

/// Virtual cameras other programs open as an ordinary webcam (OBS, a
/// browser, a video call), made by the v4l2loopback module. Named by their
/// label ("PlayPlay Out 1"); spare() lists the ones no output is using.
/// show_head sends the picture at its own size (no fitting).
struct VirtualCams : DisplayHeads {};

/// The real ones: /sys/class/video4linux/video*/name says which devices are
/// PlayPlay's loopback cameras, and pictures are written to /dev/videoN.
class V4l2Loopback final : public VirtualCams {
public:
    explicit V4l2Loopback(std::string sys_root = "/sys/class/video4linux", std::string dev_root = "/dev");
    ~V4l2Loopback() override;
    V4l2Loopback(const V4l2Loopback&) = delete;
    V4l2Loopback& operator=(const V4l2Loopback&) = delete;
    /// Every PlayPlay loopback camera, open or not, by label.
    std::vector<std::string> all();
    std::vector<std::string> spare() override;
    bool open_head(const std::string& name, std::string* error) override;
    bool show_head(const std::string& name, const core::Frame& picture) override;
    void close_head(const std::string& name) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/// A screen connector's name as the kernel prints it ("HDMI-A-2") from its
/// DRM type and number.
std::string drm_connector_name(std::uint32_t type, std::uint32_t type_id);
/// The display controller for a connector: the first one any of its
/// encoders can drive (`possible`: each encoder's possible_crtcs mask) that
/// isn't in `used` (a mask of controllers taken). -1 when none is free.
int pick_crtc(const std::vector<std::uint32_t>& possible, std::uint32_t used) noexcept;

// -------------------------------------------------------------------- hub

class IoHub {
  public:
    struct Options {
        std::uint32_t cameras = 2;
        core::FrameDesc video;  ///< program format (UYVY)
        ScanRoots roots;
        bool query = true;      ///< open devices to ask what they are
        bool hardware = true;   ///< read control devices (false: tests drive inject())
        std::string conf;       ///< io.conf; empty = nothing is saved
        std::string recordings; ///< where file outputs write; empty = no file outputs
        std::string aircheck;   ///< the aircheck's own folder; empty = no aircheck
        int scan_ms = 1500;
        GrabberFactory grabber; ///< empty = V4L2, or the stream reader for network cameras
        /// The address the stream reader opens for a network camera (with
        /// its password); empty = the device's node.
        std::function<std::string(const VideoDevice&)> stream_url;
    };
    explicit IoHub(Options o);
    ~IoHub();
    IoHub(const IoHub&) = delete;
    IoHub& operator=(const IoHub&) = delete;

    /// The switcher's camera sources (before start()).
    void attach(std::vector<CameraSource*> slots);
    /// Spare screens for display outputs (before start(); stop() before
    /// they go away). Without them display outputs can't be added.
    void attach_displays(DisplayHeads* heads) noexcept;
    /// Virtual cameras for virtual outputs (before start(); stop() before
    /// they go away). Without them virtual outputs can't be added.
    void attach_virtual(VirtualCams* cams) noexcept;
    void start();
    void stop();
    /// Engine thread: program, once a frame (for the outputs).
    void offer(const FrameRef& program) noexcept;
    /// The same, with preview and each switcher input there for routed outputs.
    void offer(const ProgramSources& sources) noexcept;

    // Cameras.
    std::vector<CameraInfo> cameras() const;
    /// `want`: "auto", "none" or a device id from devices().video.
    bool assign_camera(std::size_t slot, const std::string& want, std::string* error = nullptr);

    // Devices.
    Devices devices() const;
    void rescan();               ///< now, on the caller's thread
    std::uint64_t scans() const noexcept { return scans_.load(); }
    /// Network cameras (driver "network"), added to the cameras on each scan.
    /// "auto" never picks one: it has to be chosen for a camera source.
    void set_network(std::vector<VideoDevice> cams);
    /// Starts a device afresh on any camera source showing it (its address
    /// or password changed).
    void reopen(const std::string& device_id);

    // Control surfaces.
    bool claim(const std::string& device_id, bool on, std::string* error = nullptr);
    std::vector<std::string> claims() const;
    std::vector<Binding> bindings() const;
    bool bind(Binding b, std::string* error = nullptr);
    bool unbind(const std::string& trigger);
    /// Learning: the next press is caught instead of fired.
    void learn(bool on);
    bool learning() const;
    std::string learned() const; ///< the last trigger caught (and its device), or empty
    void clear_learned();
    /// Bound triggers that fired, for the console thread to run.
    std::vector<TriggerEvent> take_fired();
    /// A trigger from outside (tests, the API, a surface's own thread).
    void inject(TriggerEvent e);

    // Outputs.
    std::vector<OutputInfo> outputs() const;
    bool add_output(OutputConfig c, std::string* error = nullptr);
    bool set_output(const std::string& name, bool on, std::string* error = nullptr);
    bool remove_output(const std::string& name);
    /// Sends `source` (program, preview or input:N) out of the output; a
    /// running output restarts on it.
    bool route_output(const std::string& name, const std::string& source, std::string* error = nullptr);
    /// Stretches an NDI, display or virtual output to `size` with `stretch`,
    /// and changes its rate to `rate` by `retime` (empty size or rate: the
    /// source's). A running output starts again shaped.
    bool shape_output(const std::string& name, const std::string& size, const std::string& stretch,
                      const std::string& rate, const std::string& retime, std::string* error = nullptr);
    /// The encoder is built (outputs need it).
    static bool encoder() noexcept;
    /// Spare screens a display output can use (empty without any).
    std::vector<std::string> spare_screens() const;
    /// Virtual cameras no output is using (empty without attach_virtual).
    std::vector<std::string> spare_virtual() const;

    // The aircheck: a rolling recording of program (see aircheck.hpp).
    struct AircheckStatus {
        bool on = false;
        std::string state = "off"; ///< "off", "recording", "waiting for the encoder", "failed: why"
        AircheckConfig cfg;
        std::size_t pieces = 0;
        std::int64_t from = 0, to = 0; ///< Unix seconds covered (0 when empty)
        std::uint64_t bytes = 0, disk_free = 0;
        std::string saving; ///< the clip being saved now, or empty
    };
    /// Applies the settings; starts or stops recording. False (with the
    /// reason) when it can't record: no folder, or no encoder in this build.
    bool set_aircheck(const AircheckConfig& c, std::string* error = nullptr);
    AircheckStatus aircheck() const;
    /// Saves [from, to) (Unix seconds) as one file in Recordings, in the
    /// background; *name gets the file's name. An alert says when it's done.
    bool save_aircheck(std::int64_t from, std::int64_t to, std::string* name, std::string* error = nullptr);

    /// Things the operator should hear about: {level, text}.
    std::vector<std::pair<std::string, std::string>> take_alerts();

    struct Impl;

  private:
    std::unique_ptr<Impl> impl_;
    std::atomic<std::uint64_t> scans_{0};
};

/// The words "$value" in a binding's arguments replaced by `value`.
std::string bind_args(const std::string& args, int value);
bool binding_uses_value(const std::string& args);

} // namespace playplay::console
