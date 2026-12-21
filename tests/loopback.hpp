// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Whether this machine can reach its own loopback address. Image builds run
// the tests in a network namespace whose loopback is down, so the tests that
// talk TCP to themselves skip those parts there.
#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace playplay::check {

inline bool loopback_ok() {
    const int l = ::socket(AF_INET, SOCK_STREAM, 0);
    if (l < 0)
        return false;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof a;
    bool ok = ::bind(l, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && ::listen(l, 1) == 0 &&
              ::getsockname(l, reinterpret_cast<sockaddr*>(&a), &len) == 0;
    if (ok) {
        const int c = ::socket(AF_INET, SOCK_STREAM, 0);
        ok = c >= 0 && ::connect(c, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0;
        if (c >= 0)
            ::close(c);
    }
    ::close(l);
    return ok;
}

} // namespace playplay::check
