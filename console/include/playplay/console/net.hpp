// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Cameras and sources on the network, and pan, tilt and zoom heads.
//
// Finding them:
//  - ONVIF cameras answer a WS-Discovery probe (SOAP over UDP multicast
//    239.255.255.250:3702) with their name, model and device service
//    address;
//  - NDI senders and RTSP cameras that announce themselves answer an mDNS
//    question for _ndi._tcp.local and _rtsp._tcp.local.
// Discovery only asks; it changes nothing on a camera.
//
// Using them: a network camera is a stream address (rtsp, srt, rtmp, http,
// udp or a local file), shown on a camera source through ffmpeg, and
// optionally a PTZ head driven by ONVIF, VISCA over IP or raw VISCA over UDP
// or TCP. USB cameras with pan, tilt or zoom controls (UVC) are driven
// through V4L2. A camera's password is kept in a file only the console's
// user can read; it is never logged and no action returns it.
#pragma once

#include "playplay/console/io.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace playplay::cast {
struct MdnsService;
}

namespace playplay::console {

// ------------------------------------------------------------ small helpers

/// SHA-1 of `s` (20 raw bytes). Only for the WS-Security password digest
/// ONVIF asks for, never for anything that has to stay secret on its own.
std::string sha1_raw(std::string_view s);
std::string base64(std::string_view s);
/// The text inside each element with this local name (any namespace prefix).
std::vector<std::string> xml_elements(std::string_view xml, std::string_view local);
/// The text inside the first such element, or empty.
std::string xml_text(std::string_view xml, std::string_view local);
/// An attribute of the first element with this local name, or empty.
std::string xml_attr(std::string_view xml, std::string_view local, std::string_view attr);
std::string xml_escape(std::string_view s);
std::string percent_decode(std::string_view s);

// ------------------------------------------------------------ what is found

enum class NetKind : std::uint8_t { Onvif, Ndi, Rtsp };
const char* to_string(NetKind k) noexcept;

struct NetSource {
    NetKind kind = NetKind::Onvif;
    std::string id;      ///< stays the same across searches
    std::string name;    ///< what it calls itself
    std::string model;
    std::string address; ///< IPv4 address
    std::string service; ///< ONVIF: device service URL; NDI: the full source name
    std::string url;     ///< a stream address when one is known
    bool ptz = false;    ///< it says it has a PTZ head
};

/// A WS-Discovery probe for ONVIF video senders.
std::string onvif_probe(std::string_view message_id);
/// The cameras in a WS-Discovery ProbeMatches reply.
std::vector<NetSource> parse_probe_matches(std::string_view xml);
NetSource ndi_source(const cast::MdnsService& s);
NetSource rtsp_source(const cast::MdnsService& s);

// ------------------------------------------------------------------ ONVIF

struct OnvifAuth {
    std::string user, password;
};
/// The WS-Security digest: base64(sha1(nonce + created + password)).
std::string onvif_digest(std::string_view nonce, std::string_view created, std::string_view password);
/// A SOAP 1.2 envelope; with `auth`, a WS-Security UsernameToken header.
std::string onvif_envelope(std::string_view body, const OnvifAuth* auth, std::string_view nonce,
                           std::string_view created);

/// What a camera says about itself, gathered from its answers.
struct OnvifInfo {
    std::string manufacturer, model;
    std::string media_url, ptz_url; ///< service addresses
    std::string profile;            ///< the first media profile's token
    std::string stream_url;         ///< RTSP address of that profile
    bool ptz = false;               ///< the profile has a PTZ configuration
};
bool parse_capabilities(std::string_view xml, OnvifInfo& out);
bool parse_profiles(std::string_view xml, OnvifInfo& out);
bool parse_stream_uri(std::string_view xml, OnvifInfo& out);
/// A preset's token by number (from 1): a preset named "N", else the Nth.
std::string preset_token(std::string_view get_presets_xml, int n);
/// The reason in a SOAP fault, or empty when it isn't one.
std::string soap_fault(std::string_view xml);

/// Asks a camera at its device service address for its stream and PTZ
/// service (GetCapabilities, GetProfiles, GetStreamUri).
bool onvif_query(const std::string& device_url, const OnvifAuth& auth, OnvifInfo& out, std::string* error);

// ------------------------------------------------------------------ VISCA

/// VISCA commands for camera 1. Speeds run from -1 to 1; 0 stops that axis.
std::vector<std::uint8_t> visca_pan_tilt(double pan, double tilt);
std::vector<std::uint8_t> visca_zoom(double zoom);
/// Presets count from 1 (VISCA memory 0 is preset 1).
std::vector<std::uint8_t> visca_preset(int n, bool save);
std::vector<std::uint8_t> visca_home();
/// Sony's VISCA over IP header (UDP 52381) around one command.
std::vector<std::uint8_t> visca_over_ip(const std::vector<std::uint8_t>& cmd, std::uint32_t seq);

// -------------------------------------------------------------------- PTZ

class Ptz {
  public:
    virtual ~Ptz() = default;
    /// Starts moving at these speeds (-1 to 1); all zero stops.
    virtual bool move(double pan, double tilt, double zoom, std::string* error) = 0;
    virtual bool preset(int n, bool save, std::string* error) = 0;
    virtual bool home(std::string* error) = 0;
    virtual std::string describe() const = 0;
};

/// kind: "visca-ip" (Sony header, UDP 52381), "visca-udp" (raw, UDP 1259)
/// or "visca-tcp" (raw, TCP 5678). Port 0 takes the usual one.
std::unique_ptr<Ptz> visca_ptz(const std::string& kind, const std::string& host, std::uint16_t port);
std::unique_ptr<Ptz> onvif_ptz(const std::string& ptz_url, const std::string& profile, OnvifAuth auth);
/// A USB camera's own pan, tilt and zoom controls, through its V4L2 node.
/// Presets are remembered positions while the console runs.
std::unique_ptr<Ptz> uvc_ptz(const std::string& node);
bool uvc_has_ptz(const std::string& node);

const std::vector<std::string>& ptz_kinds(); ///< none, onvif, visca-ip, visca-udp, visca-tcp

// ---------------------------------------------------------------- streams

/// Shows a network stream (or a local file, looped) through ffmpeg, scaled
/// into the program size. The address must start with rtsp://, rtsps://,
/// srt://, rtmp://, rtmps://, http://, https://, udp://, rtp:// or /.
std::unique_ptr<Grabber> stream_grabber(const std::string& url, const core::FrameDesc& want);
bool stream_url_ok(std::string_view url);
bool have_ffmpeg();
/// The address with user:password@ put in, for the stream reader only.
std::string with_credentials(const std::string& url, const std::string& user, const std::string& password);

// ------------------------------------------------------------ the net hub

/// A camera the operator added.
struct NetCam {
    std::string id;   ///< "net-" + a name made from its name
    std::string name; ///< what the camera sources list calls it
    std::string url;  ///< stream address, without a password
    std::string ptz = "none";
    std::string ptz_host;
    std::uint16_t ptz_port = 0;
    std::string onvif;   ///< device service address, for ONVIF cameras
    std::string user;    ///< its password lives in the secret file
    std::string profile, ptz_url; ///< what ONVIF said
    std::string state;   ///< "ready", "asking the camera", "failed: why"
};

class NetHub {
  public:
    struct Options {
        std::string conf;   ///< netcams.conf; empty = nothing kept
        std::string secret; ///< net.secret, owner-only; empty = no passwords kept
        std::string wsd_addr = "239.255.255.250";
        std::uint16_t wsd_port = 3702;
        std::string mdns_addr = "224.0.0.251";
        std::uint16_t mdns_port = 5353;
        int listen_ms = 2000;
        int every_s = 60;    ///< search again this often (0: only when asked)
        bool network = true; ///< false: no searching and no PTZ traffic (snapshots)
        bool ndi_find = true; ///< also ask the NDI runtime, when it's installed
    };
    explicit NetHub(Options o);
    ~NetHub();
    NetHub(const NetHub&) = delete;
    NetHub& operator=(const NetHub&) = delete;

    void start();
    void stop();
    /// Search now, on the worker (the "Search" button).
    void scan_now();
    /// Search now, on this thread (tests).
    void discover_once();
    bool searching() const noexcept { return searching_.load(); }

    std::vector<NetSource> found() const;
    std::vector<NetCam> cams() const;
    /// Adds or changes a camera. An empty password keeps the saved one. An
    /// ONVIF camera with no stream address is asked for one on the worker.
    bool add_cam(NetCam c, const std::string& password, std::string* error = nullptr);
    bool remove_cam(const std::string& id);
    bool has_password(const std::string& id) const;

    /// The cameras as video devices for the I/O hub, and a count that moves
    /// whenever that list changes.
    std::vector<VideoDevice> video_devices() const;
    std::uint64_t generation() const noexcept { return gen_.load(); }
    /// The stream address with the camera's password, for the reader.
    std::string stream_url(const VideoDevice& d) const;

    /// PTZ for a camera device (a network camera with a head, or a UVC
    /// camera). Commands go to a worker, so a slow camera never holds up the
    /// console; failures come back as alerts. `ms` > 0 stops the move after
    /// that long.
    bool has_ptz(const VideoDevice& d) const;
    bool ptz_move(const VideoDevice& d, double pan, double tilt, double zoom, int ms, std::string* error = nullptr);
    bool ptz_preset(const VideoDevice& d, int n, bool save, std::string* error = nullptr);
    bool ptz_home(const VideoDevice& d, std::string* error = nullptr);
    std::uint64_t ptz_done() const noexcept { return ptz_done_.load(); }

    std::vector<std::pair<std::string, std::string>> take_alerts();

    /// Test hook: what makes a PTZ head for a camera (default: the real ones).
    using PtzFactory = std::function<std::unique_ptr<Ptz>(const NetCam* cam, const VideoDevice& d)>;
    void set_ptz_factory(PtzFactory f);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::atomic<std::uint64_t> gen_{1}, ptz_done_{0};
    std::atomic<bool> searching_{false};
};

} // namespace playplay::console
