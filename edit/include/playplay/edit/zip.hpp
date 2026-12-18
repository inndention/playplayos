// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Just enough ZIP for project files: write entries (deflated with zlib) and
// read stored or deflated entries back. No ZIP64, no encryption.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace playplay::edit::zip {

struct Entry {
    std::string name;
    std::string data;
};

/// The bytes of a ZIP holding `entries`.
std::string write(const std::vector<Entry>& entries);
/// Every entry of a ZIP, or nothing (with a reason) when it can't be read.
std::optional<std::vector<Entry>> read(std::string_view zip, std::string* error = nullptr);

} // namespace playplay::edit::zip
