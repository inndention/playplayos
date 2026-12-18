// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Scheduling: the media library, hour recipes, the 7 x 24 week grid with
// dated overrides, and the planner that turns a recipe into a timed hour.
//
// A recipe is a pattern of parts ("one station ID, two music videos, one
// program of about 28 minutes") that repeats until the hour is full or for a
// set number of turns. Each part names a category, a folder or one asset.
// Choosing what plays walks a rotation (least recently aired first), keeps
// the same asset apart by a separation window, and for a part with a target
// length climbs a ladder: one file on the mark, then a chain of files that
// adds up to the mark, then one file near the mark, then the closest there
// is. Whatever time is left at the end of the hour is filled from the
// recipe's fill category, best fit first; an hour never runs past :00.
//
// Times are station wall-clock seconds and lengths are milliseconds.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace playplay::sched {

using Ms = std::int64_t;
inline constexpr Ms kHourMs = 3'600'000;

struct Asset {
    std::string id;       ///< unique, no tabs or line breaks
    std::string title;
    std::string category; ///< e.g. "program", "music", "id", "psa"
    std::string folder;   ///< where it lives, for folder rotation
    Ms length = 0;
    /// Where the master file is: an absolute path on this box or a mounted
    /// share, or mesh://NODE/path for a file on another mesh node. Empty: no
    /// file known yet (the schedule still plans it).
    std::string file{};
};

class Library {
  public:
    /// Adds or replaces (by id). Returns false for an asset with no id, no
    /// length, or a tab or line break in a field.
    bool add(Asset a);
    const std::vector<Asset>& assets() const noexcept { return assets_; }
    const Asset* find(std::string_view id) const;
    /// Sets an asset's file. False for an unknown id or a tab or line break.
    bool set_file(std::string_view id, std::string file);
    std::vector<std::string> categories() const; ///< sorted, unique
    std::vector<std::string> folders() const;    ///< sorted, unique

  private:
    std::vector<Asset> assets_;
};

enum class PartKind : std::uint8_t { Category, Folder, Asset };

struct Part {
    PartKind kind = PartKind::Category;
    std::string value;  ///< category, folder or asset id
    int count = 1;      ///< files (or chains) per turn
    Ms target = 0;      ///< 0: any length; otherwise aim for this length
};

struct Recipe {
    std::string name;   ///< key, as the grid names it
    std::string title;  ///< what the program guide shows
    std::uint32_t colour = 0x3478DC; ///< 0xRRGGBB, for the grid
    std::vector<Part> parts;
    int cycles = 0;     ///< 0: repeat the pattern until the hour is full
    std::string fill;   ///< category that fills the end of the hour
};

/// Monday = 0 ... Sunday = 6.
struct Date {
    int year = 1970, month = 1, day = 1;
    friend bool operator==(const Date&, const Date&) = default;
    friend auto operator<=>(const Date&, const Date&) = default;
};
std::int64_t days_from_civil(Date d) noexcept; ///< days since 1970-01-01
Date civil_from_days(std::int64_t days) noexcept;
int weekday(Date d) noexcept;                  ///< 0 = Monday
std::string to_string(Date d);                 ///< YYYY-MM-DD
std::optional<Date> parse_date(std::string_view s);

/// The week grid: one recipe name per hour per weekday, and whole dated days
/// that override the weekly pattern. An empty name is an hour with nothing
/// scheduled.
struct Grid {
    std::array<std::array<std::string, 24>, 7> week{};
    std::map<Date, std::array<std::string, 24>> dated;

    const std::string& recipe_at(Date d, int hour) const;
    void copy_hour(int from_dow, int from_hour, int to_dow, int to_hour);
    void copy_day(int from_dow, int to_dow);
    /// Fills every empty hour of the week with the recipe.
    void autofill(const std::string& recipe);
};

/// When each asset last aired, for rotation and separation.
class Rotation {
  public:
    void mark(const std::string& id, std::int64_t at) { last_[id] = at; }
    std::optional<std::int64_t> last(const std::string& id) const;
    std::size_t size() const noexcept { return last_.size(); }

  private:
    std::map<std::string, std::int64_t> last_;
};

struct Item {
    const Asset* asset = nullptr;
    Ms start = 0;        ///< offset into the hour
    Ms length = 0;
    int part = -1;       ///< index into the recipe's parts; -1 = fill
};

struct Hour {
    std::string recipe;
    Date date;
    int hour = 0;
    std::vector<Item> items;
    Ms filled = 0;
    Ms gap = 0;          ///< time left before :00 that nothing could fill
    int cycles = 0;      ///< turns of the pattern that ran
    std::vector<std::string> warnings;
};

struct PlanOptions {
    Ms separation = 2 * kHourMs;  ///< the same asset no closer than this
    Ms tight_gap = 30'000;        ///< a gap above this is a warning
};

/// Plans one hour. `at` is the hour's start (station seconds); the rotation
/// is updated with what the hour plays.
Hour plan_hour(const Recipe& r, const Library& lib, Rotation& rot, Date d, int hour,
               std::int64_t at, const PlanOptions& opt = {});

struct Schedule {
    Library library;
    std::map<std::string, Recipe> recipes;
    Grid grid;

    const Recipe* recipe(std::string_view name) const;
};

/// Plans `days` days from `first` (168 hours for a week), carrying the
/// rotation from hour to hour. Hours with no recipe come back empty with a
/// warning.
std::vector<Hour> plan_days(const Schedule& s, Rotation& rot, Date first, int days,
                            const PlanOptions& opt = {});

/// A program guide entry: consecutive hours with the same recipe make one.
struct GuideEntry {
    std::int64_t start = 0; ///< station seconds
    std::uint32_t seconds = 0;
    std::string title;
};
std::vector<GuideEntry> guide(const Schedule& s, Date first, int days);

std::int64_t station_seconds(Date d, int hour) noexcept;

/// The schedule as text: one record per line, fields separated by tabs.
///   asset   <id> <ms> <category> <folder> <title>
///   file    <id> <where the master file is>     (after its asset line)
///   recipe  <name> <cycles> <fill> <RRGGBB> <title>
///   part    <recipe> <category|folder|asset> <value> <count> <target ms>
///   week    <0-6> <24 recipe names, "-" for none>
///   dated   <YYYY-MM-DD> <24 recipe names>
/// Blank lines and lines starting with # are ignored.
std::string save_text(const Schedule& s);
/// Returns the schedule, or the first bad line's number and reason.
struct LoadError {
    int line = 0;
    std::string reason;
};
std::optional<Schedule> load_text(std::string_view text, LoadError* err = nullptr);

/// A small library and recipe set for demos and the self-test: station IDs,
/// music videos, programs, PSAs and fillers with made-up titles.
Schedule demo_schedule();

std::string clock_text(Ms ms); ///< "12:34" or "1:02:03"

} // namespace playplay::sched
