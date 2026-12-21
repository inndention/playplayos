// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The Plasma desktop beside the console: the screen.desktop action. The
// handover itself (letting go of the screen and taking it back) is in main,
// which owns the screen; see handover.hpp.
#include "playplay/console/desktop.hpp"

#include "desktop_parts.hpp"

namespace playplay::console {

using R = ActionResult;

void Desktop::register_plasma_actions() {
    Actions& A = *act_;
    A.add({"screen.desktop",
           "Show the Plasma desktop on this machine's screen (GIMP, VLC, Windows shares, network settings). The "
           "console keeps running underneath: program, outputs and recording go on. Ctrl+Alt+F1, or signing out "
           "of Plasma, brings the console back.",
           Risk::Change, {}},
          [this](const json::Value&) {
              if (!plasma.available)
                  return R::fail("the Plasma desktop isn't installed on this machine");
              if (plasma.showing)
                  return R::done(json::Value(std::string("the desktop already has the screen")));
              request_plasma();
              return R::done(json::Value(std::string("starting the desktop")));
          });
}

} // namespace playplay::console
