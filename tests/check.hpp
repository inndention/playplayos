// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// A tiny test helper, so the tests build from Debian's base packages alone.
#pragma once
#include <cstdio>
#include <cstdlib>

namespace playplay::check {
inline int failures = 0;
}

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);          \
            ++playplay::check::failures;                                                           \
        }                                                                                          \
    } while (0)

#define CHECK_EQ(a, b)                                                                             \
    do {                                                                                           \
        const auto va_ = (a);                                                                      \
        const auto vb_ = (b);                                                                      \
        if (!(va_ == vb_)) {                                                                       \
            std::fprintf(stderr, "%s:%d: CHECK_EQ failed: %s == %s (%lld vs %lld)\n", __FILE__,    \
                         __LINE__, #a, #b, static_cast<long long>(va_),                            \
                         static_cast<long long>(vb_));                                             \
            ++playplay::check::failures;                                                           \
        }                                                                                          \
    } while (0)

#define CHECK_DONE()                                                                               \
    do {                                                                                           \
        if (playplay::check::failures) {                                                           \
            std::fprintf(stderr, "%d check(s) failed\n", playplay::check::failures);               \
            return EXIT_FAILURE;                                                                   \
        }                                                                                          \
        std::puts("ok");                                                                           \
        return EXIT_SUCCESS;                                                                       \
    } while (0)
