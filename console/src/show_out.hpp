// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Sends the show's four buses to PipeWire, one pw-cat each, into the null
// sinks of the same names that the image sets up (docs/nhtv.md). Writes never
// wait: when PipeWire falls behind, the block is dropped and counted, so the
// show's clock never stalls on it.
#pragma once

#include "playplay/show/buses.hpp"

#include <sys/types.h>

#include <array>
#include <cstdint>
#include <string>

namespace playplay::console {

class PwBusOut {
  public:
    PwBusOut() = default;
    ~PwBusOut();
    PwBusOut(const PwBusOut&) = delete;
    PwBusOut& operator=(const PwBusOut&) = delete;

    /// `program` is the pw-cat to run (tests point it at a stand-in).
    bool start(const std::string& program, std::string* error);
    void stop();
    bool running() const noexcept { return fd_[0] >= 0; }
    /// Every bus of the last mix.
    void write(const show::BusMatrix& m);
    std::uint64_t dropped() const noexcept { return dropped_; }

  private:
    std::array<int, show::kBusCount> fd_{-1, -1, -1, -1};
    std::array<pid_t, show::kBusCount> pid_{-1, -1, -1, -1};
    std::uint64_t dropped_ = 0;
};

/// The first pw-cat on PATH; empty when there's none.
std::string find_pw_cat();

} // namespace playplay::console
