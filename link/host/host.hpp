// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The browser host: one process per browser input. It draws a page offscreen
// and sends the pictures and sound to the engine over a frame link.
#pragma once

#include "playplay/link/link.hpp"

#include <string>

namespace playplay::browser_host {

struct Options {
    int link_fd = -1;
    int control_fd = -1;
    std::string socket;     ///< or connect to the engine here
    std::string backend = "wpe";
    std::string url = "about:blank";
    std::string user_agent;
    bool transparent = true;
    int seconds = 0;        ///< test backend: stop after this long (0 = until told)
};

/// Read whole lines from the control socket without blocking. Returns false
/// when the engine closed it.
class Control {
  public:
    explicit Control(int fd) : fd_(fd) {}
    bool poll(std::string& line);
    int fd() const noexcept { return fd_; }

  private:
    int fd_;
    std::string buf_;
};

int run_test_backend(link::Sender& tx, Control& ctl, const Options& o);
#if PLAYPLAY_HAVE_WPE
int run_wpe_backend(link::Sender& tx, Control& ctl, const Options& o);
#endif

} // namespace playplay::browser_host
