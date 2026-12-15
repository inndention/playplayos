// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Counts heap allocations made by the whole process. Linked only into tests
// and benchmarks, never into the engine.
#pragma once
#include <cstdint>

namespace playplay::testing {
std::uint64_t heap_allocations() noexcept;
}
