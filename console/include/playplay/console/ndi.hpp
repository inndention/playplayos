// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// NDI on Linux. PlayPlay OS ships no part of NDI: when the NDI runtime is
// installed on the box (the NDI Tools or SDK for Linux), the console loads it
// and NDI sources become camera inputs and the programme can go out as an
// NDI source. Without the runtime, NDI senders still show up in the Network
// tab's search (they announce themselves over mDNS); they just can't be used.
#pragma once

#include "playplay/console/io.hpp"
#include "playplay/console/net.hpp"

#include <memory>
#include <string>
#include <vector>

namespace playplay::console {

/// Where the runtime was loaded from, or why it wasn't. The runtime is looked
/// for, in order: the file in $PLAYPLAY_NDI_LIB, libndi.so.6 and libndi.so.5
/// in $NDI_RUNTIME_DIR_V6 and $NDI_RUNTIME_DIR_V5, then libndi.so.6,
/// libndi.so.5 and libndi.so on the loader's own path.
struct NdiStatus {
    bool ok = false;
    std::string library; ///< the file that was loaded
    std::string version; ///< what the runtime says it is
    std::string why;     ///< when not ok
};
NdiStatus ndi_status();
inline bool ndi_available() { return ndi_status().ok; }
/// Tests: load this file instead (only before anything has used NDI).
void ndi_use_library(const std::string& path);

/// Asks the runtime which NDI sources it can see (waits up to `wait_ms`).
std::vector<NetSource> ndi_find(int wait_ms);

/// A camera node for an NDI source: "ndi://" and its name.
std::string ndi_node(const std::string& source_name);
bool is_ndi_node(const std::string& node);
std::string ndi_name_of(const std::string& node);

/// Receives an NDI source as UYVY at the programme size, letterboxed.
std::unique_ptr<Grabber> ndi_grabber(const std::string& source_name, const core::FrameDesc& want);

/// Sends pictures as an NDI source called `name` (the runtime puts the
/// machine's name in front).
class NdiSender {
  public:
    virtual ~NdiSender() = default;
    /// One UYVY picture. False when the runtime refused it.
    virtual bool send(const std::uint8_t* uyvy, std::uint32_t width, std::uint32_t height, std::uint32_t stride,
                      core::Rate rate) = 0;
};
std::unique_ptr<NdiSender> ndi_sender(const std::string& name, std::string* error);

/// An NDI source name as an operator may type it: printable, no '|', 1 to 120
/// bytes.
bool ndi_name_ok(const std::string& name);

} // namespace playplay::console
