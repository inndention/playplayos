// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The operator desktop. Everything is drawn in software into the screen's
// canvas each frame, in this order: wallpaper, windows (bottom to top),
// taskbar, launcher, pointer. Clicks are matched against the places that were
// clickable in the last frame drawn.
#include "playplay/console/out_shape.hpp"
#include "playplay/console/links.hpp"
#include "playplay/console/mv_build.hpp"
#include "playplay/console/desktop.hpp"

#include "cg_edit.hpp"
#include "desktop_parts.hpp"
#include "files.hpp"
#include "spot_lab.hpp"
#include "render_queue.hpp"
#include "star_edit.hpp"
#include "show_out.hpp"
#include "playplay/show/callin.hpp"
#include "playplay/show/ledger.hpp"
#include "playplay/show/show_audio.hpp"
#include "playplay/console/brand.hpp"
#include "playplay/console/models.hpp"
#include "playplay/console/playout.hpp"
#include "playplay/gfx/image.hpp"
#include "playplay/gfx/pixels.hpp"
#include "playplay/edit/ai.hpp"
#include "playplay/edit/render.hpp"
#include "playplay/link/browser.hpp"

#include <linux/input-event-codes.h>
#include <sys/stat.h>
#include <sys/utsname.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace playplay::console {

using namespace desk;

namespace {

using gfx::Colour;

const Colour kDesk0{20, 23, 29, 255}, kDesk1{9, 11, 14, 255}; // Titanium background #090B0E
const Colour kBar{16, 18, 23, 255}, kBarLine{58, 64, 82, 255};
const Colour kTitleOn{40, 44, 58, 255}, kTitleOff{29, 32, 42, 255};
const Colour kClient{22, 24, 32, 255}, kBorderOn{92, 100, 126, 255}, kBorderOff{52, 57, 72, 255};
const Colour kBtn{46, 51, 66, 255}, kBtnHover{62, 69, 90, 255}, kField{14, 16, 22, 255};
const Colour kText{230, 232, 238, 255}, kDim{140, 146, 160, 255}, kFaint{96, 102, 118, 255};
const Colour kAccent{255, 115, 0, 255}, // Titanium accent #FF7300
             kRed{220, 30, 40, 255}, kGreen{30, 190, 80, 255};
const Colour kCloseHover{196, 43, 28, 255};

std::int64_t now_ns() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return std::int64_t(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

bool inside(const core::Rect& r, std::int32_t x, std::int32_t y) {
    return x >= std::int32_t(r.x) && y >= std::int32_t(r.y) && x < std::int32_t(r.x + r.w) &&
           y < std::int32_t(r.y + r.h);
}

void frame_rect(Frame& f, core::Rect r, std::uint32_t t, Colour c) noexcept {
    if (r.w < 2 * t || r.h < 2 * t)
        return;
    gfx::fill_rect_bgra(f, {r.x, r.y, r.w, t}, c);
    gfx::fill_rect_bgra(f, {r.x, r.y + r.h - t, r.w, t}, c);
    gfx::fill_rect_bgra(f, {r.x, r.y, t, r.h}, c);
    gfx::fill_rect_bgra(f, {r.x + r.w - t, r.y, t, r.h}, c);
}

/// Darken what is already there (shadows), by keep/256.
void darken(Frame& f, core::Rect r, std::uint32_t keep) noexcept {
    const std::uint32_t x1 = std::min(r.x + r.w, f.desc.width), y1 = std::min(r.y + r.h, f.desc.height);
    for (std::uint32_t y = r.y; y < y1; ++y) {
        auto* p = reinterpret_cast<std::uint8_t*>(f.data) + std::size_t(y) * f.stride + std::size_t(r.x) * 4;
        for (std::uint32_t x = r.x; x < x1; ++x, p += 4) {
            p[0] = std::uint8_t(p[0] * keep >> 8);
            p[1] = std::uint8_t(p[1] * keep >> 8);
            p[2] = std::uint8_t(p[2] * keep >> 8);
        }
    }
}

/// A view onto part of a frame: drawing into it draws into `f` at `r`.
void sub_frame(const Frame& f, core::Rect r, Frame& out) noexcept {
    r.w = std::min(r.w, f.desc.width > r.x ? f.desc.width - r.x : 0);
    r.h = std::min(r.h, f.desc.height > r.y ? f.desc.height - r.y : 0);
    out.desc = {r.w, r.h, core::PixelFormat::BGRA8};
    out.data = f.data + std::size_t(r.y) * f.stride + std::size_t(r.x) * 4;
    out.stride = f.stride;
}

const char* app_blurb(App a) {
    switch (a) {
    case App::Multiviewer: return "Preview, program and every source";
    case App::Switcher: return "Pick sources, cut, dissolve and wipe";
    case App::Graphics: return "Lower third and crawl";
    case App::BrowserInputs: return "Web pages as live sources";
    case App::WebPage: return "Look at any web page";
    case App::Health: return "Self-test, timing and the machine";
    case App::Cast: return "Send program to TVs and Chromecasts";
    case App::Grid: return "The week, hour by hour, in recipes";
    case App::HourLog: return "Every item in the picked hour";
    case App::Recipes: return "What an hour is made of";
    case App::StarEdit: return "Cut video: timeline, titles and a model to ask";
    case App::SpotLab: return "Make an ad, promo or PSA from a short brief";
    case App::Files: return "Files here and on the mesh: copy, send, ingest";
    case App::Assistant: return "Ask a model to run the console for you";
    case App::Automations: return "Run actions or jobs on a timer or an event";
    case App::Settings: return "Model keys, the mesh, API token, clock, the assistant's limits";
    case App::IO: return "Cameras, control surfaces, devices and outputs";
    case App::CG: return "Graphics with animations in, out and loops";
    case App::OnAir: return "The channel: on air now, the rundown, the library and the as-run";
    }
    return "";
}

Colour app_colour(App a) {
    switch (a) {
    case App::Multiviewer: return {52, 120, 220, 255};
    case App::Switcher: return {210, 50, 60, 255};
    case App::Graphics: return {150, 80, 210, 255};
    case App::BrowserInputs: return {20, 160, 150, 255};
    case App::WebPage: return {40, 150, 210, 255};
    case App::Health: return {40, 170, 80, 255};
    case App::Cast: return {230, 130, 40, 255};
    case App::Grid: return {60, 140, 230, 255};
    case App::HourLog: return {90, 160, 120, 255};
    case App::Recipes: return {200, 90, 150, 255};
    case App::StarEdit: return {240, 200, 40, 255};
    case App::SpotLab: return {235, 95, 70, 255};
    case App::Files: return {70, 180, 210, 255};
    case App::Assistant: return {120, 110, 240, 255};
    case App::Automations: return {110, 190, 60, 255};
    case App::Settings: return {140, 150, 165, 255};
    case App::IO: return {60, 200, 170, 255};
    case App::CG: return {230, 70, 150, 255};
    case App::OnAir: return {225, 40, 50, 255};
    }
    return kDim;
}

const char* app_letter(App a) {
    switch (a) {
    case App::Multiviewer: return "M";
    case App::Switcher: return "S";
    case App::Graphics: return "G";
    case App::BrowserInputs: return "B";
    case App::WebPage: return "W";
    case App::Health: return "H";
    case App::Cast: return "C";
    case App::Grid: return "#";
    case App::HourLog: return "L";
    case App::Recipes: return "R";
    case App::StarEdit: return "E";
    case App::SpotLab: return "A";
    case App::Files: return "F";
    case App::Assistant: return "?";
    case App::Automations: return "@";
    case App::Settings: return "*";
    case App::IO: return "I";
    case App::CG: return "T";
    case App::OnAir: return "O";
    }
    return "?";
}

/// str cut on a character boundary so it fits in room pixels.
std::string fit_text(gfx::TextRenderer& t, std::string str, std::uint32_t room) {
    if (!t.ok())
        return str;
    while (!str.empty() && t.measure(str) > room) {
        str.pop_back();
        while (!str.empty() && (static_cast<unsigned char>(str.back()) & 0xC0) == 0x80)
            str.pop_back();
        if (!str.empty() && (static_cast<unsigned char>(str.back()) & 0xC0) == 0xC0)
            str.pop_back();
    }
    return str;
}

/// The Titanium artwork icon for an app, where the pack has one.
BrandIcon brand_icon(App a) {
    switch (a) {
    case App::Multiviewer: return BrandIcon::Monitor;
    case App::StarEdit: return BrandIcon::Edit;
    case App::Automations: return BrandIcon::Automation;
    case App::IO: return BrandIcon::Encode;
    default: return BrandIcon::Count;
    }
}

/// An app's icon in an is x is square: the artwork icon when there is one,
/// else the coloured square with the app's letter.
void draw_app_icon(Frame& s, App a, std::uint32_t x, std::uint32_t y, std::uint32_t is, gfx::TextRenderer& icf) {
    if (const gfx::Image* img = Brand::get().icon(brand_icon(a), is)) {
        gfx::draw_image(s, *img, std::int32_t(x), std::int32_t(y));
        return;
    }
    gfx::fill_rect_bgra(s, {x, y, is, is}, app_colour(a));
    if (icf.ok())
        icf.draw(s, std::int32_t(x + (is - icf.measure(app_letter(a))) / 2), std::int32_t(y + (is + icf.ascender()) / 2 - 1),
                 app_letter(a), kText);
}

struct Group {
    const char* name;
    std::vector<App> apps;
};
const std::vector<Group>& groups() {
    static const std::vector<Group> g = {
        {"AIR", {App::OnAir, App::Switcher, App::Multiviewer, App::Graphics, App::CG}},
        {"INPUTS", {App::IO, App::BrowserInputs, App::WebPage}},
        {"SCHEDULE", {App::Grid, App::HourLog, App::Recipes}},
        {"MAKE", {App::StarEdit, App::SpotLab}},
        {"FILES", {App::Files}},
        {"OUTPUTS", {App::Cast}},
        {"SYSTEM", {App::Health, App::Settings}},
        {"CONTROL", {App::Assistant, App::Automations}},
    };
    return g;
}

std::string lower(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

/// US keyboard layout: the character a key types, or 0.
char key_char(int code, bool shift) {
    struct Row {
        int first;
        const char* plain;
        const char* shifted;
    };
    static const Row rows[] = {
        {KEY_1, "1234567890-=", "!@#$%^&*()_+"},
        {KEY_Q, "qwertyuiop[]", "QWERTYUIOP{}"},
        {KEY_A, "asdfghjkl;'`", "ASDFGHJKL:\"~"},
        {KEY_BACKSLASH, "\\zxcvbnm,./", "|ZXCVBNM<>?"},
    };
    for (const Row& r : rows) {
        const int n = static_cast<int>(std::strlen(r.plain));
        if (code >= r.first && code < r.first + n)
            return (shift ? r.shifted : r.plain)[code - r.first];
    }
    if (code == KEY_SPACE)
        return ' ';
    return 0;
}

/// Turn what the operator typed into an address a browser can open.
std::string as_address(std::string s) {
    while (!s.empty() && s.front() == ' ')
        s.erase(s.begin());
    while (!s.empty() && s.back() == ' ')
        s.pop_back();
    if (s.empty())
        return s;
    if (s.find("://") == std::string::npos && s.rfind("about:", 0) != 0)
        s = "https://" + s;
    return s;
}

std::string read_first_line(const char* path) {
    std::ifstream f(path);
    std::string s;
    std::getline(f, s);
    return s;
}


// What a clickable place does.
enum class Act : std::uint8_t {
    Field,      // value = text box
    Start,      // the PLAY PLAY button
    Tray,       // value: 0 alerts list, 1 clear all, 2 meters (Health), 100 + i dismiss alert i
    Task,       // taskbar button, value = app
    Launch,     // launcher entry, value = app
    WinMin,
    WinMax,
    WinClose,
    PreviewSrc, // value = source
    ProgramSrc, // value = source
    Cut,
    Auto,
    Wipe,
    L3Toggle,
    CrawlToggle,
    L3Update,
    CrawlUpdate,
    BrowserLoad,
    BrowserReload,
    BrowserPreview, // value = source
    WebGo,
    WebToInput,
    CastScan,
    CastToggle, // value = row in the Cast window
    GridCell,   // value = weekday * 24 + hour
    GridPaint,  // value = recipe index: put it in the picked hour
    GridWeek,   // value 0 = back a week, 1 = this week, 2 = on a week
    GridCopyDay,
    GridPasteDay,
    GridFill,
    GridClear,
    SchedSave,
    OpenHourLog,
    RecipePick, // value = recipe index
    PartMore,   // value = part
    PartLess,
    PartDrop,
    PartAdd,    // value = category index
    TurnsMore,
    TurnsLess,
    EditBtn,    // value = what (see click_hot)
    EditMedia,  // value = media row
    EditClip,   // value = clip id
    EditLane,   // value = track: pick it and move the playhead
    EditRuler,  // move the playhead
    EditMute,   // value = track
    EditLock,   // value = track
    SpotBtn,    // value = what (see click_hot)
    FilesBtn,   // value = what (see click_hot)
    FilesRow,   // value = row: pick it (a picked folder: open it)
    FilesPick,  // value = row: add to or take from the picked files
    FilesPlace, // value = place index
    AssistBtn,  // value: 0 ask, 1 stop, 2 clear, 3 allow, 4 deny, 5 older, 6 newer
    AutoBtn,    // value: 0 add
    AutoRow,    // value = row * 4 + (0 on/off, 1 run, 2 delete)
    SetBtn,     // the Settings window (see settings_click)
    IoBtn,      // the I/O window (see io_click)
    CgBtn,      // the CG editor (see cg_click)
    Plasma,     // the launcher's Plasma desktop button
    OnAirBtn,   // the On Air window (see onair_click)
    MenuItem,   // a right-click menu's entry (the menu handles its own clicks)
    OnAirRow,   // value = rundown row: pick it
    OnAirLib,   // value = library row * 2 + (1: play next, 0: add at the end)
    OnAirCat,   // value = 0 all, else category index + 1
    MvBtn,      // the Multiviewer window: 0 layout, 1 edit, 2 new, 3 remove, 100+ a tile (see mv_click)
};

} // namespace

const char* app_name(App a) noexcept {
    switch (a) {
    case App::Multiviewer: return "Multiviewer";
    case App::Switcher: return "Switcher";
    case App::Graphics: return "Graphics";
    case App::BrowserInputs: return "Browser inputs";
    case App::WebPage: return "Web page";
    case App::Health: return "System health";
    case App::Cast: return "Cast to screens";
    case App::Grid: return "Week grid";
    case App::HourLog: return "Hour log";
    case App::Recipes: return "Recipes";
    case App::StarEdit: return "Star Edit";
    case App::SpotLab: return "Spot Lab";
    case App::Files: return "Files";
    case App::Assistant: return "Assistant";
    case App::Automations: return "Automations";
    case App::Settings: return "Settings";
    case App::IO: return "Inputs and outputs";
    case App::CG: return "CG editor";
    case App::OnAir: return "On Air";
    }
    return "";
}

struct Desktop::Hot {
    core::Rect r;
    int owner;        // app index, or -1 taskbar, -2 launcher
    Act act;
    std::uint32_t value;
    std::string key;  // stable name for find()
};

struct Desktop::Menu {
    struct Item {
        std::string label;
        std::function<void()> run;
        bool gap = false;    ///< a line above it
        bool danger = false; ///< takes something away or goes to air
    };
    bool open = false;
    std::int32_t x = 0, y = 0;
    std::string title;
    std::vector<Item> items;
    std::size_t sel = 0; ///< keyboard choice
    core::Rect box{};    ///< where it was drawn
    std::uint32_t row_h = 0, head_h = 0;
};

struct Desktop::Fonts {
    std::uint32_t scale = 0;
    std::unique_ptr<gfx::TextRenderer> ui, small, bold, icon;
    std::unique_ptr<gfx::TextRenderer> big; // Star Edit's preview titles
    std::uint32_t big_px = 0;
};

struct Desktop::Web {
    std::unique_ptr<link::BrowserInput> in;
    core::FrameRef last;
    std::string url, status = "Type an address and press Enter";
};


namespace {

sched::Date station_today() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    return {tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday};
}

sched::Date monday_of(sched::Date d) {
    return sched::civil_from_days(sched::days_from_civil(d) - sched::weekday(d));
}

const char* kDayShort[7] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
const char* kMonthShort[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                               "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

std::string day_text(sched::Date d) {
    return std::string(kDayShort[sched::weekday(d)]) + " " + std::to_string(d.day) + " " +
           kMonthShort[(d.month + 11) % 12];
}

Colour rgb(std::uint32_t c) {
    return {std::uint8_t(c >> 16), std::uint8_t(c >> 8), std::uint8_t(c), 255};
}

Colour shade(Colour c, int pct) {
    return {std::uint8_t(c.r * pct / 100), std::uint8_t(c.g * pct / 100), std::uint8_t(c.b * pct / 100), 255};
}

} // namespace

namespace {
// The assistant, Star Edit and Spot Lab share one key file: the state
// folder's, unless one was named.
DesktopConfig with_key_file(DesktopConfig c) {
    if (c.ai_key_file.empty() && !c.state_dir.empty())
        c.ai_key_file = c.state_dir + "/ai-keys";
    return c;
}
} // namespace

Desktop::Desktop(DesktopConfig cfg)
    : cfg_(with_key_file(std::move(cfg))), mv_(std::make_unique<Multiviewer>()), f_(std::make_unique<Fonts>()),
      web_(std::make_unique<Web>()), sc_(std::make_unique<Sched>()),
      se_(std::make_unique<detail::StarEdit>(cfg_.edit_project, cfg_.ai_key_file)),
      sl_(std::make_unique<detail::SpotLab>(cfg_.spot_folder, cfg_.ai_key_file)),
      fm_(std::make_unique<detail::Files>(detail::FilesSetup{cfg_.files_home, cfg_.media_folder, sl_->root(),
                                                             [&] {
                                                                 if (!cfg_.edit_project.empty())
                                                                     return std::filesystem::path(cfg_.edit_project)
                                                                         .parent_path()
                                                                         .string();
                                                                 const char* h = std::getenv("HOME");
                                                                 return std::string(h && *h ? h : "/tmp") + "/StarEdit";
                                                             }(),
                                                             cfg_.mesh_config})),
      cg_(std::make_unique<detail::CgEdit>([&] {
          if (!cfg_.graphics_folder.empty())
              return cfg_.graphics_folder;
          if (!cfg_.state_dir.empty())
              return cfg_.state_dir + "/graphics";
          const char* h = std::getenv("HOME");
          return std::string(h && *h ? h : "/tmp") + "/PlayPlay/Graphics";
      }())) {
    static_assert(std::size_t(kFieldCount) <= kFields, "make Desktop::kFields bigger");
    spot_fields();
    cg_fields();
    sc_->path = cfg_.schedule_path;
    sc_->today = cfg_.today ? *cfg_.today : station_today();
    sc_->monday = monday_of(sc_->today);
    sc_->dow = sched::weekday(sc_->today);
    {
        const std::time_t t = std::time(nullptr);
        std::tm tm{};
        localtime_r(&t, &tm);
        sc_->hour = cfg_.today ? 12 : tm.tm_hour;
    }
    bool loaded = false;
    if (!sc_->path.empty()) {
        std::ifstream in(sc_->path, std::ios::binary);
        if (in) {
            std::ostringstream text;
            text << in.rdbuf();
            sched::LoadError err;
            if (auto got = sched::load_text(text.str(), &err)) {
                sc_->s = std::move(*got);
                sc_->status = "Schedule loaded";
                loaded = true;
            } else {
                sc_->status = "Schedule file line " + std::to_string(err.line) + ": " + err.reason +
                              " (showing the demo; saving would replace the file)";
            }
        } else {
            sc_->status = "New schedule: starting from the demo";
        }
    } else {
        sc_->status = "Demo schedule (no schedule file)";
    }
    if (!loaded)
        sc_->s = sched::demo_schedule();
    if (!sc_->s.recipes.empty())
        sc_->recipe = sc_->s.recipes.begin()->first;
    // Start the way an operator works: the multiviewer, with the switcher
    // and graphics beside it.
    open(App::Multiviewer);
    open(App::Graphics);
    open(App::Switcher);

    // The command layer, the assistant and automations.
    if (!cfg_.state_dir.empty())
        set_ = ConsoleSettings::load(cfg_.state_dir + "/console.conf");
    act_ = std::make_unique<Actions>();
    const std::string key_file = this->key_file();
    ai_route_ = std::make_shared<AiRoute>();
    ai_route_->set(set_.ai_route);
    sv_ = std::make_unique<SetView>();
    iv_ = std::make_unique<IoView>();
    load_ = std::make_unique<LoadMeter>();
    model_ = ModelCall([key_file, route_of = ai_route_](const std::string& system, const std::vector<std::pair<std::string, std::string>>& msgs,
                                 std::string* error) {
            edit::ai::Harness h(edit::ai::Settings::from_env(key_file));
            edit::ai::Request r;
            r.route = route_of->get();
            r.system = system;
            r.max_tokens = 4096;
            for (const auto& [role, text] : msgs)
                r.messages.push_back({role, text});
            edit::ai::Result res = h.complete(r);
            if (!res.ok && error)
                *error = res.error;
            return res.ok ? res.text : std::string();
        });
    ai_ = std::make_unique<Assistant>(*act_, model_);
    setup_chat(*ai_);
    auto_ = std::make_unique<Automations>(*act_, cfg_.state_dir.empty() ? std::string()
                                                                       : cfg_.state_dir + "/automations.json");
    {
        std::string err;
        if (!auto_->load(&err))
            alert("warning", "Automations: " + err);
    }
    auto_->ask = [this](const std::string& prompt, const std::string& who) {
        return ai_->ask(prompt, true, who);
    };
    auto_->attach();
    register_actions();
    register_io_actions();
    register_cg_actions();
    register_agent_actions();
    rq_ = std::make_unique<detail::RenderQueue>([&] {
        if (!cfg_.state_dir.empty())
            return cfg_.state_dir + "/render-logs";
        const char* h = std::getenv("HOME");
        return std::string(h && *h ? h : "/tmp") + "/.cache/playplay/render-logs";
    }());
    rq_->set_scaler(set_.render_scaler);
    rq_->set_retime(set_.render_rate, set_.render_retime);
    models_ = std::make_unique<ModelStore>(models_dir(), model_catalog());
    register_render_actions();
    register_model_actions();
    register_cache_actions();
    register_studio_actions();
    register_scene_actions();
    register_heal_actions();
    register_aircheck_actions();
    register_plasma_actions();
    register_playout_actions();
    register_share_actions();
    show_setup();
    register_show_actions();
    ledger_setup();
    register_ledger_actions();
    callin_tick();
    callin_setup();
    register_callin_actions();
    links_setup();
    mv_setup();
    cache_setup();
}

Desktop::~Desktop() = default;

void Desktop::tick(const State& st) {
    st_ = st;
    if (want_l3_ && *want_l3_ == st.lower_third)
        want_l3_.reset();
    if (want_crawl_ && *want_crawl_ == st.crawl)
        want_crawl_.reset();
    act_->pump();
    ai_->tick();
    onair_tick();
    for (auto it = chats_.begin(); it != chats_.end();) {
        it->second->tick();
        // A command-line conversation nobody has used for half an hour goes.
        const std::int64_t idle = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::system_clock::now().time_since_epoch())
                                      .count() -
                                  it->second->last_active_ms();
        if (!it->second->busy() && idle > 30 * 60 * 1000)
            it = chats_.erase(it);
        else
            ++it;
    }
    const std::int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::system_clock::now().time_since_epoch())
                                    .count();
    auto_->tick(now_ms);
    watch_load(now_ms);
    cache_tick(now_ms);
    studio_tick(now_ms);
    scene_tick();
    heal_tick();
    aircheck_tick(now_ms);
    io_tick();
    render_tick();
    links_tick(now_ms);
    mv_tick(now_ms);
    share_tick(now_ms);
    show_tick();
    ledger_tick(now_ms);
    if (now_ms - callin_tick_ms_ >= 5000) {
        callin_tick_ms_ = now_ms;
        callin_tick();
    }
    // The assistant may want the time; keep its notes current (a minute at a time).
    if (now_ms / 60000 != clock_min_) {
        clock_min_ = now_ms / 60000;
        const std::time_t t = std::time_t(now_ms / 1000);
        std::tm tm{};
        localtime_r(&t, &tm);
        char buf[64];
        std::strftime(buf, sizeof buf, "%A %Y-%m-%d %H:%M", &tm);
        ai_->extra_prompt = std::string("The console's local time is ") + buf + ".";
        for (auto& [id, c] : chats_)
            c->extra_prompt = ai_->extra_prompt;
    }
}

void Desktop::alert(const std::string& level, const std::string& text, const std::string& from) {
    const std::int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::system_clock::now().time_since_epoch())
                                    .count();
    // The same alert again only refreshes its time.
    for (auto& a : alerts_)
        if (a.text == text && a.level == level) {
            a.at_ms = now_ms;
            return;
        }
    alerts_.push_back({now_ms, level, text, from});
    if (alerts_.size() > 50)
        alerts_.erase(alerts_.begin());
    if (act_) {
        json::Value d = json::Value::object();
        d["level"] = level;
        d["text"] = text;
        d["from"] = from;
        act_->emit("alert", std::move(d));
    }
}

void Desktop::clear_alerts() {
    alerts_.clear();
    alerts_seen_ = 0;
}

void Desktop::dismiss_alert(std::size_t i) {
    if (i >= alerts_.size())
        return;
    alerts_.erase(alerts_.begin() + std::ptrdiff_t(i));
    alerts_seen_ = std::min(alerts_seen_, alerts_.size());
}

int Desktop::cpu_load() const noexcept { return load_->cpu(); }
int Desktop::gpu_load() const noexcept { return load_->gpu(); }
int Desktop::mem_load() const noexcept { return load_->mem(); }

void Desktop::watch_load(std::int64_t now_ms) {
    if (now_ms < next_load_ms_)
        return;
    if (next_load_ms_ == 0)
        next_disk_ms_ = now_ms + 10000; // let the box settle first
    next_load_ms_ = now_ms + 1000;
    load_->sample();
    // The CPU: an alert after 30 seconds over the line, and again only once
    // it has come back down a little.
    const int cpu = load_->cpu();
    if (cpu >= 0 && cpu >= set_.cpu_alert_pct) {
        if (++cpu_high_s_ >= 30 && !cpu_alerted_) {
            cpu_alerted_ = true;
            alert("warning", "The CPU has been over " + std::to_string(set_.cpu_alert_pct) + "% for 30 seconds",
                  "system");
        }
    } else {
        cpu_high_s_ = 0;
        if (cpu >= 0 && cpu < set_.cpu_alert_pct - 5)
            cpu_alerted_ = false;
    }
    // The disks: the system, the state folder and the media folder, every
    // 30 seconds; one alert per disk until it has room again.
    if (now_ms < next_disk_ms_)
        return;
    next_disk_ms_ = now_ms + 30000;
    std::vector<std::pair<std::string, std::string>> disks = {{"/", "The system disk"}};
    if (!cfg_.state_dir.empty())
        disks.push_back({cfg_.state_dir, "The disk with the console's settings"});
    if (!cfg_.media_folder.empty())
        disks.push_back({cfg_.media_folder, "The media disk"});
    std::vector<dev_t> seen;
    for (const auto& [path, what] : disks) {
        struct stat st{};
        if (::stat(path.c_str(), &st) != 0 || std::find(seen.begin(), seen.end(), st.st_dev) != seen.end())
            continue;
        seen.push_back(st.st_dev);
        const int used = disk_used_pct(path);
        const auto flagged = std::find(disk_alerted_.begin(), disk_alerted_.end(), path);
        if (used >= set_.disk_alert_pct && flagged == disk_alerted_.end()) {
            disk_alerted_.push_back(path);
            alert("warning", what + " is " + std::to_string(used) + "% full", "system");
        } else if (used >= 0 && used < set_.disk_alert_pct - 2 && flagged != disk_alerted_.end()) {
            disk_alerted_.erase(flagged);
        }
    }
}

const sched::Schedule& Desktop::schedule() const { return sc_->s; }

sched::Date Desktop::grid_monday() const { return sc_->monday; }

edit::Editor& Desktop::star_editor() { return se_->editor; }
std::int64_t Desktop::star_playhead() const { return se_->playhead; }
void Desktop::star_seek(std::int64_t us) { se_->seek(us); }
const std::string& Desktop::star_status() const { return se_->status; }

const spot::Job& Desktop::spot_job() const { return sl_->job(); }
const std::string& Desktop::spot_status() const { return sl_->status; }
void Desktop::spot_wait() {
    sl_->wait();
    spot_fields();
}

void Desktop::files_go(const std::string& path) {
    fm_->go_path(path);
    files_top_ = 0;
}
std::vector<std::string> Desktop::files_names() const {
    std::vector<std::string> out;
    for (std::size_t i : fm_->shown())
        out.push_back(fm_->rows()[i].name);
    return out;
}
const std::string& Desktop::files_status() const { return fm_->status; }
const std::string& Desktop::files_media() const { return fm_->media_dir(); }
void Desktop::files_wait() {
    fm_->wait();
    files_take();
}

void Desktop::files_take() {
    int n = 0;
    json::Value added = json::Value::array();
    for (sched::Asset& a : fm_->take_assets()) {
        json::Value x = json::Value::object();
        x["id"] = a.id;
        x["title"] = a.title;
        x["category"] = a.category;
        if (sc_->s.library.add(std::move(a))) {
            added.push(std::move(x));
            ++n;
        }
    }
    if (n) {
        sc_->changed();
        sc_->status = std::to_string(n) + (n == 1 ? " file" : " files") + " added to the library from Files";
        if (act_) {
            // Automations can start on "on files.ingested".
            json::Value d = json::Value::object();
            d["count"] = n;
            d["items"] = std::move(added);
            act_->emit("files.ingested", std::move(d));
        }
    }
}

void Desktop::spot_fields() {
    const spot::Brief& b = sl_->job().brief();
    fields_[SpotName] = b.name;
    fields_[SpotHeadline] = b.headline;
    fields_[SpotPoints] = detail::SpotLab::points_text(b);
    fields_[SpotAction] = b.action;
    fields_[SpotContact] = b.contact;
    for (int i = SpotName; i <= SpotContact; ++i)
        edited_[std::size_t(i)] = false;
}

void Desktop::spot_brief() {
    sl_->edit_brief(detail::SpotLab::from_form(sl_->job().brief(), fields_[SpotName], fields_[SpotHeadline],
                                               fields_[SpotPoints], fields_[SpotAction], fields_[SpotContact]));
    for (int i = SpotName; i <= SpotContact; ++i)
        edited_[std::size_t(i)] = false;
}

void Desktop::select_hour(int weekday, int hour) {
    sc_->dow = std::clamp(weekday, 0, 6);
    sc_->hour = std::clamp(hour, 0, 23);
}

bool Desktop::save_schedule(std::string* error) {
    auto fail = [&](std::string why) {
        sc_->status = "Not saved: " + why;
        if (error)
            *error = why;
        return false;
    };
    if (sc_->path.empty())
        return fail("no schedule file is set");
    const std::string tmp = sc_->path + ".new";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << sched::save_text(sc_->s);
        out.flush();
        if (!out)
            return fail("cannot write " + tmp);
    }
    if (std::rename(tmp.c_str(), sc_->path.c_str()) != 0) {
        std::remove(tmp.c_str());
        return fail("cannot replace " + sc_->path);
    }
    sc_->unsaved = false;
    sc_->status = "Saved";
    return true;
}

// ---- windows ---------------------------------------------------------------

Desktop::Win* Desktop::find_win(App a) {
    for (auto& w : wins_)
        if (w->app == a)
            return w.get();
    return nullptr;
}

const Desktop::Win* Desktop::find_win(App a) const {
    for (const auto& w : wins_)
        if (w->app == a)
            return w.get();
    return nullptr;
}

void Desktop::raise(Win& w) {
    auto it = std::find_if(wins_.begin(), wins_.end(), [&](const auto& p) { return p.get() == &w; });
    if (it == wins_.end())
        return;
    auto keep = std::move(*it);
    wins_.erase(it);
    wins_.push_back(std::move(keep));
    focus_field_ = -1;
}

void Desktop::open(App a) {
    static std::uint64_t opened = 0;
    if (Win* w = find_win(a)) {
        w->minimized = false;
        raise(*w);
        return;
    }
    auto w = std::make_unique<Win>();
    w->app = a;
    w->order = ++opened;
    if (W_)
        place_default(*w);
    wins_.push_back(std::move(w));
    focus_field_ = -1;
}

void Desktop::close(App a) {
    wins_.erase(std::remove_if(wins_.begin(), wins_.end(), [&](const auto& w) { return w->app == a; }),
                wins_.end());
    focus_field_ = -1;
    if (a == App::WebPage && web_->in) { // nobody is looking: stop its browser
        web_->in->stop();
        web_->in.reset();
        web_->last = {};
        web_->status = "Type an address and press Enter";
    }
}

void Desktop::minimize(App a) {
    if (Win* w = find_win(a)) {
        w->minimized = true;
        focus_field_ = -1;
    }
}

std::optional<App> Desktop::focused() const {
    for (auto it = wins_.rbegin(); it != wins_.rend(); ++it)
        if (!(*it)->minimized)
            return (*it)->app;
    return std::nullopt;
}

std::vector<WindowInfo> Desktop::windows() const {
    std::vector<WindowInfo> out;
    const auto f = focused();
    for (const auto& w : wins_)
        out.push_back({w->app,
                       {std::uint32_t(std::max(0, w->x)), std::uint32_t(std::max(0, w->y)), std::uint32_t(w->w),
                        std::uint32_t(w->h)},
                       w->minimized,
                       w->maximized,
                       f && *f == w->app});
    return out;
}

core::Rect Desktop::desktop_area() const {
    const std::uint32_t tb = std::max(32u, H_ / 27);
    return {0, 0, W_, H_ > tb ? H_ - tb : 0};
}

void Desktop::place_default(Win& w) {
    const core::Rect a = desktop_area();
    const double W = a.w, H = a.h;
    struct Frac {
        double x, y, w, h;
    };
    Frac f{};
    switch (w.app) {
    case App::Multiviewer: f = {0.008, 0.015, 0.646, 0.72}; break;
    case App::Switcher: f = {0.662, 0.015, 0.330, 0.50}; break;
    case App::Graphics: f = {0.662, 0.53, 0.330, 0.455}; break;
    case App::BrowserInputs: f = {0.16, 0.10, 0.42, 0.58}; break;
    case App::WebPage: f = {0.20, 0.06, 0.52, 0.66}; break;
    case App::Health: f = {0.30, 0.16, 0.30, 0.52}; break;
    case App::Cast: f = {0.24, 0.12, 0.38, 0.56}; break;
    case App::Grid: f = {0.03, 0.02, 0.56, 0.96}; break;
    case App::HourLog: f = {0.60, 0.02, 0.38, 0.62}; break;
    case App::Recipes: f = {0.60, 0.30, 0.38, 0.66}; break;
    case App::StarEdit: f = {0.015, 0.02, 0.97, 0.96}; break;
    case App::SpotLab: f = {0.04, 0.03, 0.92, 0.93}; break;
    case App::Files: f = {0.06, 0.04, 0.84, 0.90}; break;
    case App::Assistant: f = {0.50, 0.04, 0.46, 0.90}; break;
    case App::Automations: f = {0.10, 0.08, 0.62, 0.80}; break;
    case App::Settings: f = {0.20, 0.05, 0.60, 0.86}; break;
    case App::IO: f = {0.12, 0.05, 0.72, 0.80}; break;
    case App::CG: f = {0.05, 0.04, 0.90, 0.90}; break;
    case App::OnAir: f = {0.03, 0.03, 0.94, 0.92}; break;
    }
    w.x = std::int32_t(f.x * W);
    w.y = std::int32_t(f.y * H);
    w.w = std::int32_t(f.w * W);
    w.h = std::int32_t(f.h * H);
    clamp(w);
}

void Desktop::clamp(Win& w) {
    const core::Rect a = desktop_area();
    const std::int32_t minw = std::min<std::int32_t>(std::max<std::int32_t>(280, W_ / 7), a.w);
    const std::int32_t minh = std::min<std::int32_t>(std::max<std::int32_t>(180, H_ / 6), a.h);
    w.w = std::clamp<std::int32_t>(w.w, minw, std::int32_t(a.w));
    w.h = std::clamp<std::int32_t>(w.h, minh, std::int32_t(a.h));
    w.x = std::clamp<std::int32_t>(w.x, 0, std::int32_t(a.w) - w.w);
    w.y = std::clamp<std::int32_t>(w.y, 0, std::int32_t(a.h) - w.h);
}

core::Rect Desktop::title_bar(const Win& w) const {
    const std::uint32_t th = std::max(26u, H_ / 34);
    return {std::uint32_t(w.x), std::uint32_t(w.y), std::uint32_t(w.w), th};
}

core::Rect Desktop::client(const Win& w) const {
    const core::Rect t = title_bar(w);
    const std::uint32_t h = std::uint32_t(w.h) > t.h + 1 ? std::uint32_t(w.h) - t.h - 1 : 0;
    return {std::uint32_t(w.x) + 1, t.y + t.h, std::uint32_t(w.w) - 2, h};
}

Desktop::Win* Desktop::top_at(std::int32_t x, std::int32_t y) {
    for (auto it = wins_.rbegin(); it != wins_.rend(); ++it) {
        Win& w = **it;
        if (!w.minimized && w.w && x >= w.x && y >= w.y && x < w.x + w.w && y < w.y + w.h)
            return &w;
    }
    return nullptr;
}

// ---- launcher --------------------------------------------------------------

void Desktop::toggle_launcher() {
    launcher_ = !launcher_;
    search_.clear();
    sel_ = 0;
    focus_field_ = -1;
}

void Desktop::set_search(const std::string& s) {
    search_ = s;
    sel_ = 0;
}

std::vector<App> Desktop::launcher_items() const {
    std::vector<App> out;
    const std::string q = lower(search_);
    for (const Group& g : groups())
        for (App a : g.apps)
            if (q.empty() || lower(app_name(a)).find(q) != std::string::npos ||
                lower(app_blurb(a)).find(q) != std::string::npos)
                out.push_back(a);
    return out;
}

void Desktop::launch_selected() {
    const auto items = launcher_items();
    if (sel_ < items.size()) {
        launcher_ = false;
        search_.clear();
        open(items[sel_]);
    }
}

// ---- input -----------------------------------------------------------------

std::vector<Command> Desktop::take_commands() {
    std::vector<Command> out;
    out.swap(out_);
    return out;
}

std::optional<core::Rect> Desktop::find(const std::string& key) const {
    for (auto it = hot_.rbegin(); it != hot_.rend(); ++it)
        if (it->key == key)
            return it->r;
    return std::nullopt;
}

void Desktop::pointer_move(std::int32_t x, std::int32_t y) {
    px_ = W_ ? std::clamp<std::int32_t>(x, 0, std::int32_t(W_) - 1) : x;
    py_ = H_ ? std::clamp<std::int32_t>(y, 0, std::int32_t(H_) - 1) : y;
    if (drag_ == Drag::None || wins_.empty())
        return;
    if (drag_ == Drag::Scrub) {
        se_->seek(se_->view_start + std::int64_t(px_ - edit_x0_) * se_->per_px);
        return;
    }
    if (drag_ == Drag::Clip)
        return; // drawn where the pointer is; moved on release
    Win& w = *wins_.back();
    if (drag_ == Drag::Move) {
        w.x = std::int32_t(grab_rect_.x) + px_ - grab_x_;
        w.y = std::int32_t(grab_rect_.y) + py_ - grab_y_;
    } else {
        w.w = std::int32_t(grab_rect_.w) + px_ - grab_x_;
        w.h = std::int32_t(grab_rect_.h) + py_ - grab_y_;
        // Grow only down and right: keep the top left where it is.
        const core::Rect a = desktop_area();
        w.w = std::min(w.w, std::int32_t(a.w) - w.x);
        w.h = std::min(w.h, std::int32_t(a.h) - w.y);
    }
    clamp(w);
}

void Desktop::click_hot(const Hot& h) {
    auto app_of = [&]() { return static_cast<App>(h.owner); };
    switch (h.act) {
    case Act::Field:
        focus_field_ = int(h.value);
        break;
    case Act::Start:
        toggle_launcher();
        break;
    case Act::Tray:
        if (h.value == 0) {
            alerts_open_ = !alerts_open_;
            launcher_ = false;
            if (alerts_open_)
                alerts_seen_ = alerts_.size();
        } else if (h.value == 1) {
            clear_alerts();
            alerts_open_ = false;
        } else if (h.value == 2) {
            alerts_open_ = false;
            open(App::Health);
        } else if (h.value >= 100 && h.value < 999) {
            dismiss_alert(h.value - 100);
            alerts_seen_ = alerts_.size();
            if (alerts_.empty())
                alerts_open_ = false;
        }
        break;
    case Act::Task: {
        Win* w = find_win(static_cast<App>(h.value));
        if (!w)
            break;
        const auto f = focused();
        if (!w->minimized && f && *f == w->app)
            minimize(w->app);
        else
            open(w->app);
        break;
    }
    case Act::Plasma:
        launcher_ = false;
        search_.clear();
        request_plasma();
        break;
    case Act::Launch:
        launcher_ = false;
        search_.clear();
        open(static_cast<App>(h.value));
        break;
    case Act::WinMin:
        minimize(app_of());
        break;
    case Act::WinMax:
        if (Win* w = find_win(app_of())) {
            if (w->maximized) {
                w->x = std::int32_t(w->restore.x);
                w->y = std::int32_t(w->restore.y);
                w->w = std::int32_t(w->restore.w);
                w->h = std::int32_t(w->restore.h);
                w->maximized = false;
            } else {
                w->restore = {std::uint32_t(w->x), std::uint32_t(w->y), std::uint32_t(w->w), std::uint32_t(w->h)};
                const core::Rect a = desktop_area();
                w->x = 0;
                w->y = 0;
                w->w = std::int32_t(a.w);
                w->h = std::int32_t(a.h);
                w->maximized = true;
            }
            clamp(*w);
        }
        break;
    case Act::WinClose:
        close(app_of());
        break;
    case Act::PreviewSrc:
        out_.push_back({Op::Preview, h.value, {}, {}});
        break;
    case Act::ProgramSrc:
        // Straight to air: put it on preview, then cut.
        out_.push_back({Op::Preview, h.value, {}, {}});
        out_.push_back({Op::Cut, 0, {}, {}});
        break;
    case Act::Cut: out_.push_back({Op::Cut, 0, {}, {}}); break;
    case Act::Auto: out_.push_back({Op::Auto, 0, {}, {}}); break;
    case Act::Wipe: out_.push_back({Op::Wipe, 0, {}, {}}); break;
    case Act::L3Toggle: out_.push_back({Op::LowerThird, 0, {}, {}}); break;
    case Act::CrawlToggle: out_.push_back({Op::Crawl, 0, {}, {}}); break;
    case Act::L3Update: submit_field(L3Name); break;
    case Act::CrawlUpdate: submit_field(CrawlText); break;
    case Act::BrowserLoad: submit_field(BrowserUrl); break;
    case Act::BrowserReload: out_.push_back({Op::BrowserReload, 0, {}, {}}); break;
    case Act::BrowserPreview: out_.push_back({Op::Preview, h.value, {}, {}}); break;
    case Act::WebGo: submit_field(WebUrl); break;
    case Act::CastScan: out_.push_back({Op::CastScan, 0, {}, {}}); break;
    case Act::CastToggle:
        if (h.value / 2 < cast_ids_.size())
            out_.push_back({(h.value & 1) ? Op::CastStop : Op::CastStart, 0, cast_ids_[h.value / 2], {}});
        break;
    case Act::GridCell:
        sc_->dow = int(h.value / 24);
        sc_->hour = int(h.value % 24);
        if (const sched::Hour* hr = sc_->at(sc_->dow, sc_->hour); hr && sc_->s.recipe(hr->recipe))
            sc_->recipe = hr->recipe;
        break;
    case Act::GridPaint: {
        const auto names = sc_->names();
        if (h.value < names.size()) {
            sc_->s.grid.week[std::size_t(sc_->dow)][std::size_t(sc_->hour)] = names[h.value];
            sc_->recipe = names[h.value];
            sc_->hour = std::min(sc_->hour + 1, 23); // paint down the day
            sc_->changed();
        }
        break;
    }
    case Act::GridWeek: {
        const std::int64_t m = sched::days_from_civil(sc_->monday);
        sc_->monday = h.value == 1 ? monday_of(sc_->today) : sched::civil_from_days(m + (h.value == 0 ? -7 : 7));
        sc_->dirty = true;
        break;
    }
    case Act::GridCopyDay:
        sc_->clip = sc_->s.grid.week[std::size_t(sc_->dow)];
        sc_->status = std::string("Copied ") + kDayShort[sc_->dow];
        break;
    case Act::GridPasteDay:
        if (sc_->clip) {
            sc_->s.grid.week[std::size_t(sc_->dow)] = *sc_->clip;
            sc_->status = std::string("Pasted onto ") + kDayShort[sc_->dow];
            sc_->changed();
        }
        break;
    case Act::GridFill:
        if (sc_->s.recipe(sc_->recipe)) {
            sc_->s.grid.autofill(sc_->recipe);
            sc_->changed();
        }
        break;
    case Act::GridClear:
        sc_->s.grid.week[std::size_t(sc_->dow)][std::size_t(sc_->hour)].clear();
        sc_->changed();
        break;
    case Act::SchedSave: save_schedule(); break;
    case Act::OpenHourLog: open(App::HourLog); break;
    case Act::RecipePick: {
        const auto names = sc_->names();
        if (h.value < names.size())
            sc_->recipe = names[h.value];
        break;
    }
    case Act::PartMore:
    case Act::PartLess:
    case Act::PartDrop:
        if (sched::Recipe* r = sc_->picked(); r && h.value < r->parts.size()) {
            auto& part = r->parts[h.value];
            if (h.act == Act::PartMore)
                part.count = std::min(part.count + 1, 20);
            else if (h.act == Act::PartLess)
                part.count = std::max(part.count - 1, 1);
            else
                r->parts.erase(r->parts.begin() + std::ptrdiff_t(h.value));
            sc_->changed();
        }
        break;
    case Act::PartAdd: {
        const auto cats = sc_->s.library.categories();
        if (sched::Recipe* r = sc_->picked(); r && h.value < cats.size()) {
            r->parts.push_back({sched::PartKind::Category, cats[h.value], 1, 0});
            sc_->changed();
        }
        break;
    }
    case Act::TurnsMore:
    case Act::TurnsLess:
        if (sched::Recipe* r = sc_->picked()) {
            r->cycles = h.act == Act::TurnsMore ? std::min(r->cycles + 1, 12) : std::max(r->cycles - 1, 0);
            sc_->changed();
        }
        break;
    case Act::EditBtn: {
        detail::StarEdit& E = *se_;
        switch (h.value) {
        case 0: E.save(); break;
        case 1: E.undo(); break;
        case 2: E.redo(); break;
        case 3: E.split(); break;
        case 4: E.razor(); break;
        case 5: E.remove(false); break;
        case 6: E.remove(true); break;
        case 7: E.add_card(false, {}); break;
        case 8: E.add_card(true, {}); break;
        case 9: E.toggle_marker(); break;
        case 10: E.snap = !E.snap; E.status = E.snap ? "Snapping on" : "Snapping off"; break;
        case 11: E.fit(edit_width_); break;
        case 12: E.play(E.rate == 0 ? 1 : 0); break;
        case 13:
        case 14: {
            const std::string err = render_timeline(h.value == 13 ? "h264" : "mpeg2-air", {});
            E.status = err.empty() ? "Rendering to " + render_folder() : "Can't render: " + err;
            break;
        }
        case 15: {
            const auto& P = E.editor.project();
            if (E.picked_media >= P.media.size()) {
                E.status = "Pick a clip in the media bin to make captions for";
                break;
            }
            const std::string err = edit_captions(P.media[E.picked_media].id);
            E.status = err.empty() ? "Making captions for " + P.media[E.picked_media].name +
                                         "; they go on the Captions track when done"
                                   : "Can't make captions: " + err;
            break;
        }
        case 20: E.set_transition(edit::TransitionKind::Cut); break;
        case 21: E.set_transition(edit::TransitionKind::Dissolve); break;
        case 22: E.set_transition(edit::TransitionKind::Dip); break;
        case 23: E.set_transition(edit::TransitionKind::Wipe); break;
        case 24: E.change_speed(false); break;
        case 25: E.change_speed(true); break;
        case 26: E.toggle_fade(true); break;
        case 27: E.toggle_fade(false); break;
        case 30: submit_field(EditAsk); break;
        case 31: submit_field(EditPath); break;
        case 32: E.add_picked_media(); break;
        default:
            if (h.value >= 40 && h.value < 40 + edit::scene_tools().size())
                E.scene_change(edit::scene_tools()[h.value - 40].args);
            break;
        }
        break;
    }
    case Act::SpotBtn: {
        detail::SpotLab& L = *sl_;
        // Typed but not yet sent: take it into the brief first.
        bool typed = false;
        for (int i = SpotName; i <= SpotContact; ++i)
            typed = typed || edited_[std::size_t(i)];
        if (typed && h.value < 75)
            spot_brief();
        spot::Brief b = L.job().brief();
        const std::uint32_t v = h.value;
        auto pick = [&](auto list, std::uint32_t at, std::string& into) {
            if (at < list.size())
                into = std::string(list[at]);
            L.edit_brief(b);
        };
        if (v < 4) {
            b.seconds = spot::Limits::presets[v];
            L.edit_brief(b);
        } else if (v >= 10 && v < 14) {
            pick(spot::kKinds, v - 10, b.kind);
        } else if (v >= 20 && v < 32) {
            pick(spot::kMoods, v - 20, b.mood);
        } else if (v >= 40 && v < 44) {
            pick(spot::kAspects, v - 40, b.aspect);
        } else if (v >= 50 && v < 53) {
            pick(spot::kLayouts, v - 50, b.look.layout);
        } else if (v >= 80 && v < 80 + std::uint32_t(spot::kStageCount)) {
            L.run(spot::Stage(v - 80));
        } else {
            switch (v) {
            case 60: b.voice.engine = b.voice.engine == "none" ? "auto" : "none"; L.edit_brief(b); break;
            case 61: b.writer = b.writer == "model" ? "rules" : "model"; L.edit_brief(b); break;
            case 62: b.music.source = b.music.source == "none" ? "composed" : "none"; L.edit_brief(b); break;
            case 63: b.look.dip = !b.look.dip; L.edit_brief(b); break;
            case 64: b.seed = b.seed % 9999 + 1; L.edit_brief(b); break;
            case 70: L.run(); break;
            case 71: L.approve(); break;
            case 72: L.ask_changes(); break;
            case 73:
                if (L.air(sc_->s))
                    sc_->changed();
                break;
            case 74:
                if (L.job().info(spot::Stage::Finish).state == spot::State::Done) {
                    se_->open_path(L.job().project_path());
                    open(App::StarEdit);
                } else {
                    L.status = "Make the spot first, then open it in Star Edit";
                }
                break;
            case 75: L.new_spot(); spot_fields(); break;
            case 76: L.open_next(); spot_fields(); break;
            default: break;
            }
        }
        break;
    }
    case Act::FilesBtn: {
        detail::Files& F = *fm_;
        static const char* const cats[] = {"program", "promo", "ad", "psa", "music", "id"};
        const std::uint32_t v = h.value;
        const auto places = F.places();
        std::vector<detail::Place> nodes;
        for (const auto& p : places)
            if (p.mesh())
                nodes.push_back(p);
        auto picked_files = [&] {
            std::vector<detail::FileRow> out;
            for (auto& r : F.picked_rows())
                if (!r.dir)
                    out.push_back(r);
            return out;
        };
        if (v >= 30 && v < 36) {
            files_cat_ = cats[v - 30];
            break;
        }
        switch (v) {
        case 0: F.back(); files_top_ = 0; break;
        case 1: F.up(); files_top_ = 0; break;
        case 2: F.refresh(); break;
        case 3: F.find_nodes(); break;
        case 4: case 5: case 6: {
            const detail::SortBy by = v == 4 ? detail::SortBy::Name : v == 5 ? detail::SortBy::Size : detail::SortBy::Date;
            if (F.sort == by)
                F.descending = !F.descending;
            else {
                F.sort = by;
                F.descending = by != detail::SortBy::Name; // biggest and newest first
            }
            files_top_ = 0;
            break;
        }
        case 7: files_top_ = files_top_ > 20 ? files_top_ - 20 : 0; break;
        case 8: files_top_ += 20; break;
        case 10: F.ingest(files_cat_); break;
        case 11: F.add_to_library(files_cat_); break;
        case 12: F.copy_here(); break;
        case 40: F.keep_in_sync(); break;
        case 13:
            if (nodes.empty())
                F.status = F.mesh_ready() ? "No nodes yet: press Find nodes" : "Set up the mesh config to reach other nodes";
            else
                F.send_to(nodes[files_node_ % nodes.size()]);
            break;
        case 14: if (!nodes.empty()) files_node_ = (files_node_ + 1) % nodes.size(); break;
        case 15:
            if (F.new_folder(fields_[FilesName]))
                fields_[FilesName].clear();
            break;
        case 16: {
            const auto rows = F.picked_rows();
            if (rows.size() != 1)
                F.status = "Pick one file or folder to rename";
            else if (F.rename(rows[0].path, fields_[FilesName]))
                fields_[FilesName].clear();
            break;
        }
        case 17: {
            const auto rows = F.picked_rows();
            if (rows.empty())
                F.status = "Pick what to move to the trash first";
            int moved = 0;
            for (const auto& r : rows)
                moved += F.to_trash(r.path) ? 1 : 0;
            if (moved > 1)
                F.status = "Moved " + std::to_string(moved) + " items to the trash folder";
            break;
        }
        case 18:
            F.auto_ingest = !F.auto_ingest;
            F.watch_category = files_cat_;
            F.status = F.auto_ingest ? "Watching " + F.watch_dir() + ": new video and sound go in as " + files_cat_
                                     : "Stopped watching for new files";
            break;
        case 19: {
            const auto files = picked_files();
            if (F.place().mesh())
                F.status = "Copy it here first, then open it in Star Edit";
            else if (files.empty())
                F.status = "Pick a file to open in Star Edit";
            else {
                for (const auto& r : files)
                    se_->open_path(r.path);
                open(App::StarEdit);
            }
            break;
        }
        case 20:
            if (!F.picked.empty())
                F.picked.clear();
            else
                for (std::size_t i : F.shown())
                    F.picked.insert(F.rows()[i].path);
            break;
        default: break;
        }
        break;
    }
    case Act::FilesRow:
    case Act::FilesPick: {
        detail::Files& F = *fm_;
        if (h.value >= F.rows().size())
            break;
        const detail::FileRow r = F.rows()[h.value];
        if (h.act == Act::FilesPick)
            F.toggle_pick(r.path);
        else if (r.dir && F.picked.size() == 1 && F.picked.count(r.path)) {
            F.open(r);
            files_top_ = 0;
        } else
            F.pick_only(r.path);
        break;
    }
    case Act::AssistBtn:
        switch (h.value) {
        case 0: submit_field(AssistAsk); break;
        case 1: ai_->stop(); break;
        case 2: ai_->clear(); ai_top_ = 0; break;
        case 3: ai_->allow(); break;
        case 4: ai_->deny(); break;
        case 5: ai_top_ += 4; break;
        case 6: ai_top_ = ai_top_ > 4 ? ai_top_ - 4 : 0; break;
        default:
            if (h.value >= 100)
                chat_press(h.value - 100);
            break;
        }
        break;
    case Act::AutoBtn: submit_automation(); break;
    case Act::SetBtn: settings_click(h.value); break;
    case Act::IoBtn: io_click(h.value); break;
    case Act::CgBtn: cg_click(h.value); break;
    case Act::OnAirBtn: onair_click(h.value); break;
    case Act::MvBtn: mv_click(h.value, st_.sources.size()); break;
    case Act::MenuItem: break; // the menu runs its own entries
    case Act::OnAirRow: po_pick_ = po_pick_ == int(h.value) ? -1 : int(h.value); break;
    case Act::OnAirLib: {
        const auto lib = onair_library();
        if (po_ && h.value / 2 < lib.size()) {
            share_stop("an item was added by hand");
            if (po_->add(*lib[h.value / 2], h.value % 2 == 1))
                alert("info", "Added " + (lib[h.value / 2]->title.empty() ? lib[h.value / 2]->id : lib[h.value / 2]->title) +
                                  (h.value % 2 ? " to play next" : " to the end of the rundown"), "on air");
        }
        break;
    }
    case Act::OnAirCat: {
        const auto cats = sc_->s.library.categories();
        po_cat_ = h.value == 0 || h.value > cats.size() ? std::string() : cats[h.value - 1];
        po_lib_page_ = 0;
        break;
    }
    case Act::AutoRow: {
        const auto items = auto_->list();
        const std::size_t row = h.value / 4;
        if (row >= items.size())
            break;
        const Automation& a = items[row];
        switch (h.value % 4) {
        case 0:
            auto_->enable(a.name, !a.on);
            auto_status_ = a.name + (a.on ? " switched off" : " switched on");
            break;
        case 1:
            auto_->run(a.name);
            for (const auto& x : auto_->list())
                if (x.name == a.name)
                    auto_status_ = a.name + ": " + x.last;
            break;
        case 2:
            auto_->remove(a.name);
            auto_status_ = "Deleted " + a.name;
            break;
        default: break;
        }
        break;
    }
    case Act::FilesPlace: {
        const auto places = fm_->places();
        if (h.value < places.size()) {
            fm_->go(places[h.value], places[h.value].path);
            files_top_ = 0;
        }
        break;
    }
    case Act::EditMedia: se_->picked_media = h.value; break;
    case Act::EditClip: {
        int t = 0;
        if (se_->editor.project().find(h.value, &t)) {
            se_->selected = h.value;
            se_->track = t;
        }
        break;
    }
    case Act::EditLane:
        se_->track = int(h.value);
        se_->selected = 0;
        se_->play(0);
        se_->seek(se_->view_start + std::int64_t(px_ - edit_x0_) * se_->per_px);
        break;
    case Act::EditRuler:
        se_->play(0);
        se_->seek(se_->view_start + std::int64_t(px_ - edit_x0_) * se_->per_px);
        break;
    case Act::EditMute: se_->toggle_mute(int(h.value)); break;
    case Act::EditLock: se_->toggle_lock(int(h.value)); break;
    case Act::WebToInput: {
        const std::string url = as_address(fields_[WebUrl]);
        if (!url.empty()) {
            out_.push_back({Op::BrowserUrl, 0, url, {}});
            fields_[BrowserUrl] = url;
            edited_[BrowserUrl] = false;
        }
        break;
    }
    }
}

void Desktop::pointer_button(bool down) {
    if (menu_ && menu_->open) {
        if (!down)
            return;
        const Menu& mu = *menu_;
        std::size_t hit = mu.items.size();
        if (inside(mu.box, px_, py_) && mu.row_h && py_ >= std::int32_t(mu.box.y + mu.head_h)) {
            const std::size_t i = std::size_t(py_ - std::int32_t(mu.box.y + mu.head_h)) / mu.row_h;
            if (i < mu.items.size())
                hit = i;
        }
        if (hit < mu.items.size())
            run_menu(hit);
        else if (!inside(mu.box, px_, py_))
            menu_->open = false; // a click outside only closes it
        return;
    }
    if (!down) {
        down_ = false;
        if (drag_ == Drag::Clip && (std::abs(px_ - grab_x_) > 3 || std::abs(py_ - grab_y_) > 3)) {
            int from = 0;
            if (const edit::Clip* c = se_->editor.project().find(drag_clip_, &from)) {
                const int lanes = int(se_->editor.project().tracks.size());
                const int dy = (py_ - grab_y_) / std::max<std::int32_t>(1, std::int32_t(edit_lane_h_));
                const int to = std::clamp(from + dy, 0, lanes - 1);
                se_->move_clip(drag_clip_, to, c->start + std::int64_t(px_ - grab_x_) * se_->per_px);
            }
        }
        drag_ = Drag::None;
        return;
    }
    if (down_)
        return;
    down_ = true;
    const std::int32_t x = px_, y = py_;
    const std::int64_t t = now_ns();
    const bool dbl = t - last_click_ns_ < 400'000'000 && std::abs(x - last_click_x_) < 6 && std::abs(y - last_click_y_) < 6;
    last_click_ns_ = t;
    last_click_x_ = x;
    last_click_y_ = y;

    auto hot_for = [&](int owner) -> const Hot* {
        for (auto it = hot_.rbegin(); it != hot_.rend(); ++it)
            if (it->owner == owner && inside(it->r, x, y))
                return &*it;
        return nullptr;
    };

    // The alerts list sits above the tray.
    if (alerts_open_) {
        if (const Hot* h = hot_for(-3)) {
            const Hot copy = *h;
            click_hot(copy);
            return;
        }
        if (const Hot* h = hot_for(-1); h && h->act == Act::Tray && h->value == 0) {
            const Hot copy = *h;
            click_hot(copy);
            return;
        }
        alerts_open_ = false; // a click anywhere else puts it away
    }
    // The launcher sits on top of everything.
    if (launcher_) {
        if (const Hot* h = hot_for(-2)) {
            const Hot copy = *h;
            if (copy.act != Act::Field)
                click_hot(copy);
            return;
        }
        if (const Hot* h = hot_for(-1); h && h->act == Act::Start) {
            toggle_launcher();
            return;
        }
        launcher_ = false; // a click anywhere else puts it away
        search_.clear();
    }
    if (const Hot* h = hot_for(-1)) {
        const Hot copy = *h;
        click_hot(copy);
        return;
    }
    if (y >= std::int32_t(desktop_area().h))
        return; // empty part of the taskbar
    Win* w = top_at(x, y);
    if (!w) {
        focus_field_ = -1;
        return;
    }
    const App app = w->app;
    if (wins_.back().get() != w)
        raise(*w);
    w = wins_.back().get();
    if (const Hot* h = hot_for(int(app))) {
        const Hot copy = *h;
        focus_field_ = -1;
        click_hot(copy);
        if (copy.act == Act::EditClip) {
            drag_ = Drag::Clip;
            drag_clip_ = copy.value;
            grab_x_ = x;
            grab_y_ = y;
        } else if (copy.act == Act::EditRuler) {
            drag_ = Drag::Scrub;
        }
        return;
    }
    focus_field_ = -1;
    if (inside(title_bar(*w), x, y)) {
        if (dbl) {
            click_hot({{}, int(app), Act::WinMax, 0, {}});
            return;
        }
        if (!w->maximized) {
            drag_ = Drag::Move;
            grab_x_ = x;
            grab_y_ = y;
            grab_rect_ = {std::uint32_t(w->x), std::uint32_t(w->y), std::uint32_t(w->w), std::uint32_t(w->h)};
        }
        return;
    }
    // Resize from the bottom-right corner.
    const std::int32_t grip = std::max<std::int32_t>(14, std::int32_t(H_) / 70);
    if (!w->maximized && x >= w->x + w->w - grip && y >= w->y + w->h - grip) {
        drag_ = Drag::Resize;
        grab_x_ = x;
        grab_y_ = y;
        grab_rect_ = {std::uint32_t(w->x), std::uint32_t(w->y), std::uint32_t(w->w), std::uint32_t(w->h)};
    }
}

void Desktop::submit_field(int field) {
    switch (field) {
    case L3Name:
    case L3Title:
        out_.push_back({Op::SetLowerThird, 0, fields_[L3Name], fields_[L3Title]});
        edited_[L3Name] = edited_[L3Title] = false;
        break;
    case CrawlText:
        out_.push_back({Op::SetCrawl, 0, fields_[CrawlText] + "  \xE2\x80\xA2  ", {}});
        edited_[CrawlText] = false;
        break;
    case BrowserUrl: {
        const std::string url = as_address(fields_[BrowserUrl]);
        if (!url.empty()) {
            fields_[BrowserUrl] = url;
            out_.push_back({Op::BrowserUrl, 0, url, {}});
        }
        edited_[BrowserUrl] = false;
        break;
    }
    case WebUrl: {
        const std::string url = as_address(fields_[WebUrl]);
        if (url.empty() || !cfg_.web)
            break;
        fields_[WebUrl] = url;
        web_->url = url;
        if (!web_->in) {
            link::BrowserConfig bc;
            bc.url = url;
            bc.backend = cfg_.browser_backend;
            bc.host_path = cfg_.browser_host;
            bc.format.width = 1280;
            bc.format.height = 720;
            bc.transparent = false;
            web_->in = std::make_unique<link::BrowserInput>(bc);
            std::string err;
            if (!web_->in->start(&err)) {
                web_->status = "Could not start the browser: " + err;
                web_->in.reset();
                break;
            }
            web_->status = "Opening " + url;
        } else if (web_->in->navigate(url)) {
            web_->status = "Opening " + url;
        }
        break;
    }
    case EditAsk:
        se_->ask(fields_[EditAsk]);
        edited_[EditAsk] = false;
        break;
    case EditPath:
        se_->open_path(fields_[EditPath]);
        edited_[EditPath] = false;
        break;
    case SpotName:
    case SpotHeadline:
    case SpotPoints:
    case SpotAction:
    case SpotContact:
        spot_brief();
        break;
    case FilesPath:
        fm_->go_path(fields_[FilesPath]);
        edited_[FilesPath] = false;
        files_top_ = 0;
        focus_field_ = -1;
        break;
    case FilesFilter:
        focus_field_ = -1;
        break;
    case OnAirFind:
        po_lib_page_ = 0;
        focus_field_ = -1;
        break;
    case FilesName: {
        // One thing picked: rename it. Nothing picked: a new folder.
        const auto rows = fm_->picked_rows();
        const bool ok = rows.size() == 1 ? fm_->rename(rows[0].path, fields_[FilesName]) : fm_->new_folder(fields_[FilesName]);
        if (ok)
            fields_[FilesName].clear();
        break;
    }
    case AssistAsk:
        if (ai_->ask(fields_[AssistAsk], false, "assistant")) {
            fields_[AssistAsk].clear();
            ai_top_ = 0;
        }
        edited_[AssistAsk] = false;
        break;
    case SetOpenRouter:
    case SetAnthropic:
    case SetGemini:
        save_model_keys();
        break;
    case SetMeshName:
    case SetMeshBridge:
    case SetMeshHub:
    case SetMeshToken:
    case SetMeshJoin:
        save_mesh();
        break;
    case SetRemotePass:
        save_remote_password();
        break;
    case LinkAddress:
    case LinkCode:
        link_pair_from_fields();
        break;
    case SetSharePass:
        save_share_password();
        break;
    case AutoName:
    case AutoWhen:
    case AutoDo:
        submit_automation();
        break;
    case IoAction:
    case IoArgs:
        io_click(201);
        break;
    case IoOutName:
    case IoOutTarget:
    case IoOutRate:
        io_click(400);
        break;
    case NetName:
    case NetUrl:
    case NetOnvif:
    case NetUser:
    case NetPass:
    case NetPtzHost:
        io_click(1102);
        break;
    case CgName:
    case CgText:
    case CgFieldName:
    case CgFieldValue:
    case CgTitle:
    case CgSubtitle:
        cg_submit(field);
        break;
    default:
        break;
    }
}

void Desktop::submit_automation() {
    auto trim = [](std::string s) {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
            s.erase(s.begin());
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
            s.pop_back();
        return s;
    };
    Automation a;
    a.name = trim(fields_[AutoName]);
    a.when = trim(fields_[AutoWhen]);
    const std::string what = trim(fields_[AutoDo]);
    if (!what.empty() && (what.front() == '[' || what.front() == '{')) {
        // Action calls written out as JSON: one call or a list of them.
        auto v = json::parse(what);
        if (!v) {
            auto_status_ = "What to do looks like JSON but doesn't parse";
            return;
        }
        if (v->is_object()) {
            json::Value list = json::Value::array();
            list.push(*v);
            a.calls = std::move(list);
        } else {
            a.calls = *v;
        }
        for (const auto& c : a.calls.items())
            if (!act_->has(c["action"].str())) {
                auto_status_ = "No action called " + c["action"].str();
                return;
            }
    } else {
        a.prompt = what;
    }
    if (std::string why = auto_->add(a); !why.empty()) {
        auto_status_ = why;
        return;
    }
    auto_status_ = "Saved " + a.name;
    fields_[AutoName].clear();
    fields_[AutoWhen].clear();
    fields_[AutoDo].clear();
    focus_field_ = -1;
}

void Desktop::type_into(std::string& field, const KeyPress& k) {
    if (k.code == KEY_BACKSPACE) {
        // Remove one whole UTF-8 character.
        while (!field.empty() && (static_cast<unsigned char>(field.back()) & 0xC0) == 0x80)
            field.pop_back();
        if (!field.empty())
            field.pop_back();
        return;
    }
    if (k.ctrl && k.code == KEY_U) {
        field.clear();
        return;
    }
    if (k.ctrl || k.alt)
        return;
    if (const char c = key_char(k.code, k.shift); c && field.size() < 400)
        field.push_back(c);
}

void Desktop::key(const KeyPress& k) {
    if (menu_ && menu_->open) {
        Menu& mu = *menu_;
        switch (k.code) {
        case KEY_ESC: mu.open = false; return;
        case KEY_UP: if (mu.sel > 0) --mu.sel; return;
        case KEY_DOWN: if (mu.sel + 1 < mu.items.size()) ++mu.sel; return;
        case KEY_ENTER: case KEY_KPENTER: run_menu(mu.sel); return;
        default: mu.open = false; break; // any other key closes it and goes on
        }
    }
    // The launcher: Windows key or F1.
    if (!k.repeat && (k.code == KEY_LEFTMETA || k.code == KEY_RIGHTMETA || k.code == KEY_F1 ||
                      (k.ctrl && k.code == KEY_ESC))) {
        toggle_launcher();
        return;
    }
    if (alerts_open_ && k.code == KEY_ESC) {
        alerts_open_ = false;
        return;
    }
    if (launcher_) {
        const auto items = launcher_items();
        switch (k.code) {
        case KEY_ESC: launcher_ = false; search_.clear(); return;
        case KEY_UP: if (sel_ > 0) --sel_; return;
        case KEY_DOWN: if (sel_ + 1 < items.size()) ++sel_; return;
        case KEY_ENTER: case KEY_KPENTER: launch_selected(); return;
        default:
            type_into(search_, k);
            sel_ = 0;
            return;
        }
    }
    if (focus_field_ >= 0) {
        switch (k.code) {
        case KEY_ESC: focus_field_ = -1; return;
        case KEY_ENTER: case KEY_KPENTER: submit_field(focus_field_); return;
        case KEY_TAB:
            // Between the two lower-third boxes.
            if (focus_field_ == L3Name || focus_field_ == L3Title)
                focus_field_ = focus_field_ == L3Name ? L3Title : L3Name;
            // Down Spot Lab's brief (Shift+Tab back up).
            else if (focus_field_ >= SpotName && focus_field_ <= SpotContact)
                focus_field_ = SpotName + (focus_field_ - SpotName + (k.shift ? 4 : 1)) % 5;
            // Across the automation form.
            else if (focus_field_ >= AutoName && focus_field_ <= AutoDo)
                focus_field_ = AutoName + (focus_field_ - AutoName + (k.shift ? 2 : 1)) % 3;
            // Down the model keys, and down the mesh's boxes.
            else if (focus_field_ >= SetOpenRouter && focus_field_ <= SetGemini)
                focus_field_ = SetOpenRouter + (focus_field_ - SetOpenRouter + (k.shift ? 2 : 1)) % 3;
            else if (focus_field_ >= SetMeshName && focus_field_ <= SetMeshToken)
                focus_field_ = SetMeshName + (focus_field_ - SetMeshName + (k.shift ? 3 : 1)) % 4;
            // The binding's action and its arguments; the new output's boxes.
            else if (focus_field_ == LinkAddress || focus_field_ == LinkCode)
                focus_field_ = focus_field_ == LinkAddress ? LinkCode : LinkAddress;
            else if (focus_field_ == IoAction || focus_field_ == IoArgs)
                focus_field_ = focus_field_ == IoAction ? IoArgs : IoAction;
            else if (focus_field_ >= IoOutName && focus_field_ <= IoOutRate)
                focus_field_ = IoOutName + (focus_field_ - IoOutName + (k.shift ? 2 : 1)) % 3;
            else if (focus_field_ >= NetName && focus_field_ <= NetPtzHost)
                focus_field_ = NetName + (focus_field_ - NetName + (k.shift ? 5 : 1)) % 6;
            return;
        default:
            type_into(fields_[std::size_t(focus_field_)], k);
            edited_[std::size_t(focus_field_)] = true;
            return;
        }
    }
    // Star Edit takes its own keys while it is the window in front.
    if (const auto f = focused(); f && *f == App::StarEdit && !k.alt) {
        const bool repeats = k.code == KEY_LEFT || k.code == KEY_RIGHT || k.code == KEY_COMMA || k.code == KEY_DOT;
        if ((!k.repeat || repeats) && se_->key(k.code, k.shift, k.ctrl))
            return;
    }
    if (k.repeat)
        return;
    if (k.alt && k.code == KEY_F4) {
        if (const auto f = focused())
            close(*f);
        return;
    }
    if (k.ctrl || k.alt)
        return;
    Command c;
    if (command_for_key(k.code, c))
        out_.push_back(c);
}

// ---- drawing ---------------------------------------------------------------

void Desktop::draw_background(Frame& s) {
    if (bg_w_ != W_ || bg_h_ != H_) {
        bg_.assign(std::size_t(W_) * H_ * 4, std::byte{0});
        Frame b;
        b.desc = {W_, H_, core::PixelFormat::BGRA8};
        b.data = bg_.data();
        b.stride = W_ * 4;
        // A quiet diagonal-ish gradient, lighter at the top left.
        for (std::uint32_t y = 0; y < H_; ++y) {
            auto* p = reinterpret_cast<std::uint8_t*>(b.data) + std::size_t(y) * b.stride;
            for (std::uint32_t x = 0; x < W_; ++x, p += 4) {
                const std::uint32_t t = std::min<std::uint32_t>(255, (x * 160 / W_ + y * 255 / H_) * 255 / 415);
                p[0] = std::uint8_t((kDesk0.b * (255 - t) + kDesk1.b * t) / 255);
                p[1] = std::uint8_t((kDesk0.g * (255 - t) + kDesk1.g * t) / 255);
                p[2] = std::uint8_t((kDesk0.r * (255 - t) + kDesk1.r * t) / 255);
                p[3] = 255;
            }
        }
        // The Titanium desktop picture over the desktop area, when installed.
        const core::Rect area = desktop_area();
        const gfx::Image* wall = Brand::get().wallpaper(area.w, area.h);
        if (wall)
            gfx::draw_image(b, *wall, std::int32_t(area.x), std::int32_t(area.y));
        else if (f_->bold && f_->bold->ok()) {
            gfx::TextRenderer big(gfx::default_font_path(), std::max(24u, H_ / 14));
            if (big.ok()) {
                const std::string mark = "PLAY PLAY";
                const std::uint32_t mw = big.measure(mark);
                const std::uint32_t area_h = desktop_area().h;
                big.draw(b, std::int32_t(W_ > mw + W_ / 30 ? W_ - mw - W_ / 30 : 0),
                         std::int32_t(area_h - area_h / 14), mark, {255, 255, 255, 18});
            }
        }
        bg_w_ = W_;
        bg_h_ = H_;
    }
    const std::size_t row = std::size_t(W_) * 4;
    for (std::uint32_t y = 0; y < H_; ++y)
        std::memcpy(reinterpret_cast<std::uint8_t*>(s.data) + std::size_t(y) * s.stride,
                    bg_.data() + y * row, row);
}

void Desktop::draw(Frame& screen, const Switcher& sw, const State& st) {
    sw_seen_ = &sw;
    ++frame_;
    W_ = screen.desc.width;
    H_ = screen.desc.height;
    if (f_->scale != H_) {
        const std::string font = gfx::default_font_path();
        f_->ui = std::make_unique<gfx::TextRenderer>(font, std::max(12u, H_ / 56));
        f_->small = std::make_unique<gfx::TextRenderer>(font, std::max(10u, H_ / 74));
        f_->bold = std::make_unique<gfx::TextRenderer>(font, std::max(13u, H_ / 50));
        f_->icon = std::make_unique<gfx::TextRenderer>(font, std::max(10u, H_ / 64));
        f_->scale = H_;
        bg_w_ = 0;
    }
    for (auto& w : wins_) {
        if (!w->w)
            place_default(*w);
        else
            clamp(*w);
    }
    // Text boxes show the engine's text until the operator edits them.
    const std::string* from[4] = {&st.l3_name, &st.l3_title, &st.crawl_text, &st.browser_url};
    for (int i = 0; i < 4; ++i) {
        if (focus_field_ == i || edited_[std::size_t(i)])
            continue;
        std::string v = *from[i];
        if (i == CrawlText) { // the crawl repeats with a separator: show the words
            const std::string sep = "  \xE2\x80\xA2  ";
            if (v.size() >= sep.size() && v.compare(v.size() - sep.size(), sep.size(), sep) == 0)
                v.resize(v.size() - sep.size());
        }
        fields_[std::size_t(i)] = v;
    }
    // The web page window's own browser.
    if (web_->in) {
        if (frame_ % 15 == 0)
            web_->in->poll();
        core::FrameRef f;
        if (web_->in->receiver().take({frame_, core::rates::ntsc_29_97, 0}, f) && f) {
            web_->last = f;
            web_->status = web_->url;
        }
    }

    if (sl_->poll() && focus_field_ < SpotName)
        spot_fields();
    if (find_win(App::StarEdit))
        se_->tick(now_ns());
    else
        se_->play(0);
    // Files: finished listings and copies, the watch folder, and what the
    // path and filter boxes say.
    fm_->poll();
    fm_->tick(now_ns() / 1'000'000);
    files_take();
    if (focus_field_ != FilesPath && !edited_[FilesPath])
        fields_[FilesPath] = fm_->dir();
    if (fm_->filter != fields_[FilesFilter]) {
        fm_->filter = fields_[FilesFilter];
        files_top_ = 0;
    }
    hot_.clear();
    draw_background(screen);
    for (auto& w : wins_)
        if (!w->minimized)
            draw_window(screen, *w, sw, st);
    draw_taskbar(screen, st);
    if (alerts_open_)
        draw_alerts(screen);
    if (launcher_)
        draw_launcher(screen);
    if (menu_ && menu_->open)
        draw_menu(screen);
    if (show_pointer)
        draw_pointer(screen);
}

void Desktop::draw_window(Frame& s, Win& w, const Switcher& sw, const State& st) {
    const bool on = wins_.back().get() == &w;
    const core::Rect fr{std::uint32_t(w.x), std::uint32_t(w.y), std::uint32_t(w.w), std::uint32_t(w.h)};
    const std::uint32_t sh = std::max(4u, H_ / 180);
    if (!w.maximized) {
        darken(s, {fr.x + sh, fr.y + fr.h, fr.w, sh}, 120);
        darken(s, {fr.x + fr.w, fr.y + sh, sh, fr.h}, 120);
    }
    const core::Rect tb = title_bar(w);
    gfx::fill_rect_bgra(s, tb, on ? kTitleOn : kTitleOff);
    if (on)
        gfx::fill_rect_bgra(s, {tb.x, tb.y, tb.w, 2}, kAccent);
    // Icon and title.
    const std::uint32_t is = tb.h * 6 / 10, ix = tb.x + tb.h / 3, iy = tb.y + (tb.h - is) / 2;
    draw_app_icon(s, w.app, ix, iy, is, *f_->icon);
    auto& uf = *f_->ui;
    if (uf.ok())
        uf.draw(s, std::int32_t(ix + is + tb.h / 3), std::int32_t(tb.y + (tb.h + uf.ascender()) / 2 - 1),
                app_name(w.app), on ? kText : kDim);
    // Minimise, maximise, close.
    const std::uint32_t bw = tb.h * 14 / 10;
    const char* glyph[3] = {"\xE2\x80\x94", w.maximized ? "\xE2\x9D\x90" : "\xE2\x98\x90", "\xE2\x9C\x95"};
    const Act acts[3] = {Act::WinMin, Act::WinMax, Act::WinClose};
    const char* keys[3] = {"min", "max", "close"};
    for (int i = 0; i < 3; ++i) {
        const core::Rect b{tb.x + tb.w - std::uint32_t(3 - i) * bw, tb.y, bw, tb.h};
        if (inside(b, px_, py_) && !launcher_ && drag_ == Drag::None)
            gfx::fill_rect_bgra(s, {b.x, b.y + (on ? 2u : 0u), b.w, b.h - (on ? 2u : 0u)}, i == 2 ? kCloseHover : kBtnHover);
        if (uf.ok())
            uf.draw(s, std::int32_t(b.x + (b.w - uf.measure(glyph[i])) / 2), std::int32_t(b.y + (b.h + uf.ascender()) / 2 - 1),
                    glyph[i], kText);
        hot_.push_back({b, int(w.app), acts[i], 0, std::string("win.") + lower(app_name(w.app)) + "." + keys[i]});
    }
    // Client area.
    const core::Rect cr = client(w);
    frame_rect(s, {fr.x, tb.y + tb.h - 1, fr.w, fr.h - tb.h + 1}, 1, on ? kBorderOn : kBorderOff);
    Frame view;
    sub_frame(s, cr, view);
    gfx::fill_rect_bgra(view, {0, 0, view.desc.width, view.desc.height}, kClient);
    draw_app(view, w, cr, sw, st);
    // Resize grip.
    if (!w.maximized) {
        const std::uint32_t g = std::max(14u, H_ / 70);
        for (std::uint32_t i = 0; i < 3; ++i) {
            const std::uint32_t d = (i + 1) * g / 4;
            gfx::fill_rect_bgra(s, {fr.x + fr.w - 3 - d, fr.y + fr.h - 5, 2, 2}, kFaint);
            gfx::fill_rect_bgra(s, {fr.x + fr.w - 5, fr.y + fr.h - 3 - d, 2, 2}, kFaint);
        }
    }
}

void Desktop::draw_app(Frame& v, Win& w, core::Rect at, const Switcher& sw, const State& st) {
    const int owner = int(w.app);
    const std::string prefix = lower(app_name(w.app)) + ".";
    auto& uf = *f_->ui;
    auto& sf = *f_->small;
    auto& bf = *f_->bold;
    const bool text = uf.ok();
    const std::uint32_t VW = v.desc.width, VH = v.desc.height;
    const std::uint32_t m = std::max(8u, H_ / 100);
    const std::uint32_t bh = std::max(26u, H_ / 32);

    auto put = [&](gfx::TextRenderer& t, std::uint32_t x, std::uint32_t y_top, const std::string& str, Colour c) {
        if (text)
            t.draw(v, std::int32_t(x), std::int32_t(y_top + t.ascender()), str, c);
    };
    auto clip_text = [&](gfx::TextRenderer& t, std::string str, std::uint32_t room) {
        if (!text)
            return str;
        while (!str.empty() && t.measure(str) > room) {
            str.pop_back();
            while (!str.empty() && (static_cast<unsigned char>(str.back()) & 0xC0) == 0x80)
                str.pop_back();
            if (!str.empty() && (static_cast<unsigned char>(str.back()) & 0xC0) == 0xC0)
                str.pop_back();
        }
        return str;
    };
    auto wrap = [&](gfx::TextRenderer& t, const std::string& str, std::uint32_t room) {
        std::vector<std::string> lines;
        std::istringstream in(str);
        std::string para;
        while (std::getline(in, para)) {
            std::istringstream words(para);
            std::string word, line;
            while (words >> word) {
                const std::string next = line.empty() ? word : line + " " + word;
                if (!line.empty() && text && t.measure(next) > room) {
                    lines.push_back(line);
                    line = word;
                } else {
                    line = next;
                }
            }
            lines.push_back(line);
        }
        return lines;
    };
    auto hot = [&](core::Rect r, Act a, std::uint32_t value, const std::string& key) {
        // Keep only what shows inside the window.
        if (r.x >= VW || r.y >= VH)
            return;
        r.w = std::min(r.w, VW - r.x);
        r.h = std::min(r.h, VH - r.y);
        hot_.push_back({{r.x + at.x, r.y + at.y, r.w, r.h}, owner, a, value, prefix + key});
    };
    auto button = [&](core::Rect r, const std::string& label, Act a, std::uint32_t value, const std::string& key,
                      std::optional<Colour> lit = std::nullopt) {
        const bool hover = inside({r.x + at.x, r.y + at.y, r.w, r.h}, px_, py_) && !launcher_ && drag_ == Drag::None;
        gfx::fill_rect_bgra(v, r, lit ? *lit : hover ? kBtnHover : kBtn);
        if (hover && lit)
            frame_rect(v, r, 1, kText);
        if (text) {
            const std::uint32_t tw = uf.measure(label);
            uf.draw(v, std::int32_t(r.x + (r.w > tw ? (r.w - tw) / 2 : 2)), std::int32_t(r.y + (r.h + uf.ascender()) / 2 - 1),
                    label, kText);
        }
        hot(r, a, value, key);
    };
    auto field = [&](core::Rect r, int idx, const std::string& placeholder) {
        const bool focus = focus_field_ == idx && wins_.back().get() == &w;
        gfx::fill_rect_bgra(v, r, kField);
        frame_rect(v, r, focus ? 2 : 1, focus ? kAccent : kBorderOff);
        std::string dots;
        if (secret_field(idx)) {
            // A key being typed shows as dots, one per character.
            for (unsigned char c : fields_[std::size_t(idx)])
                if ((c & 0xC0) != 0x80)
                    dots += "\xE2\x80\xA2";
        }
        const std::string& s = secret_field(idx) ? dots : fields_[std::size_t(idx)];
        if (text) {
            // Show the end of a long entry, where the typing is.
            // Not typing: show the start.
            std::size_t from = 0;
            const std::uint32_t room = r.w > 2 * m + 4 ? r.w - 2 * m - 4 : 0;
            std::string shown;
            if (focus) {
                while (from < s.size() && uf.measure(s.substr(from)) > room) {
                    ++from;
                    while (from < s.size() && (static_cast<unsigned char>(s[from]) & 0xC0) == 0x80)
                        ++from;
                }
                shown = s.substr(from);
            } else {
                shown = s;
                while (!shown.empty() && uf.measure(shown) > room) {
                    shown.pop_back();
                    while (!shown.empty() && (static_cast<unsigned char>(shown.back()) & 0xC0) == 0x80)
                        shown.pop_back();
                    if (!shown.empty() && (static_cast<unsigned char>(shown.back()) & 0xC0) == 0xC0)
                        shown.pop_back();
                }
            }
            const std::int32_t base = std::int32_t(r.y + (r.h + uf.ascender()) / 2 - 1);
            std::int32_t end = std::int32_t(r.x + m);
            if (shown.empty() && !focus) {
                std::string hint = placeholder;
                while (!hint.empty() && uf.measure(hint) > room) {
                    hint.pop_back();
                    while (!hint.empty() && (static_cast<unsigned char>(hint.back()) & 0xC0) == 0x80)
                        hint.pop_back();
                    if (!hint.empty() && (static_cast<unsigned char>(hint.back()) & 0xC0) == 0xC0)
                        hint.pop_back();
                }
                uf.draw(v, end, base, hint, kFaint);
            }
            else
                end = uf.draw(v, end, base, shown, kText);
            if (focus && (frame_ / 15) % 2 == 0)
                gfx::fill_rect_bgra(v, {std::uint32_t(end + 1), r.y + r.h / 5, 2, r.h * 3 / 5}, kAccent);
        }
        hot(r, Act::Field, std::uint32_t(idx), "field." + std::to_string(idx));
    };
    auto picture = [&](core::Rect r, const FrameRef& f, const std::string& label, Colour tally) {
        const std::uint32_t lh = text ? sf.line_height() + 6 : 14;
        gfx::fill_rect_bgra(v, {r.x, r.y, r.w, lh}, tally);
        put(sf, r.x + 6, r.y + 3, label, kText);
        const core::Rect area{r.x, r.y + lh, r.w, r.h > lh ? r.h - lh : 0};
        if (f)
            blit_scaled(*f, v, area);
        else
            gfx::fill_rect_bgra(v, area, {0, 0, 0, 255});
        frame_rect(v, r, 2, tally);
    };
    auto source_name = [&](std::uint32_t i) { return i < st.sources.size() ? st.sources[i] : std::string("?"); };
    const std::uint32_t n = std::uint32_t(sw.source_count());

    switch (w.app) {
    case App::Multiviewer: {
        const bool custom = mv_draw_window(v, sw);
        if (!custom)
            mv_->draw(v, sw, st);
        // Layout chooser and editor along the bottom right.
        auto wide = [&](const std::string& t2) { return (text ? uf.measure(t2) : std::uint32_t(8 * t2.size())) + 2 * m; };
        const std::string lay_l = "Layout: " + (custom ? mv_shown_ : std::string("Standard"));
        std::vector<std::tuple<std::string, std::uint32_t, std::string>> btns = {{lay_l, 0, "mv_layout"}};
        if (custom) {
            btns.emplace_back(mv_edit_ ? "Done" : "Edit", 1, "mv_edit");
            if (mv_edit_)
                btns.emplace_back("Remove layout", 3, "mv_remove");
        }
        btns.emplace_back("New layout", 2, "mv_new");
        std::uint32_t x = VW;
        const std::uint32_t by = VH > bh + m ? VH - bh - m : 0;
        for (auto it = btns.rbegin(); it != btns.rend(); ++it) {
            const std::uint32_t bw2 = wide(std::get<0>(*it));
            if (x < bw2 + m)
                break;
            x -= bw2 + m;
            button({x, by, bw2, bh}, std::get<0>(*it), Act::MvBtn, std::get<1>(*it), std::get<2>(*it),
                   std::get<1>(*it) == 1 && mv_edit_ ? std::optional<Colour>(kAccent) : std::nullopt);
        }
        if (custom && mv_edit_) {
            // Each tile is a button: a click shows the next source in it.
            if (const auto l = mv_book_->find(mv_shown_)) {
                for (std::size_t i = 0; i < l->tiles.size(); ++i) {
                    const MvTile& t = l->tiles[i];
                    const std::uint32_t x0 = t.x * VW / l->cols, y0 = t.y * VH / l->rows;
                    const std::uint32_t x1 = (t.x + t.w) * VW / l->cols, y1 = (t.y + t.h) * VH / l->rows;
                    frame_rect(v, {x0, y0, x1 - x0, y1 - y0}, 1, kAccent);
                    hot({x0, y0, x1 - x0, y1 > y0 + bh + m && y1 > by ? std::min(y1, by) - y0 : y1 - y0}, Act::MvBtn,
                        100 + std::uint32_t(i), "mv_tile." + std::to_string(i + 1));
                }
                if (text)
                    put(sf, m, by + (bh - sf.line_height()) / 2, "Click a tile to change what it shows.", kText);
            }
        }
        break;
    }

    case App::Switcher: {
        // Pictures on top, then the preview and program rows, transitions
        // and the keyers.
        const std::uint32_t rows_h = 4 * bh + 3 * (text ? sf.line_height() : 12) + 8 * m;
        const std::uint32_t pic_h = VH > rows_h + m ? VH - rows_h - m : 0;
        std::uint32_t pw = (VW - 3 * m) / 2;
        const std::uint32_t lh = text ? sf.line_height() + 6 : 14;
        if (pic_h > lh)
            pw = std::min(pw, (pic_h - lh) * 16 / 9);
        const std::uint32_t ph = pw * 9 / 16 + lh;
        const std::uint32_t px0 = (VW - 2 * pw - m) / 2;
        picture({px0, m, pw, ph}, sw.preview(), "PREVIEW  " + source_name(st.preview), kGreen);
        picture({px0 + pw + m, m, pw, ph}, sw.program(),
                "PROGRAM  " + source_name(st.program) + (st.in_transition ? "  (moving)" : ""), kRed);
        std::uint32_t y = m + ph + m;
        const std::uint32_t bw = n ? (VW - (n + 1) * m) / n : 0;
        for (int row = 0; row < 2; ++row) {
            put(sf, m, y, row == 0 ? "PREVIEW" : "PROGRAM (straight to air)", kDim);
            y += (text ? sf.line_height() : 12) + m / 2;
            for (std::uint32_t i = 0; i < n; ++i) {
                const bool sel = row == 0 ? i == st.preview : i == st.program;
                std::optional<Colour> lit;
                if (sel)
                    lit = row == 0 ? Colour{20, 120, 52, 255} : Colour{160, 24, 32, 255};
                button({m + i * (bw + m), y, bw, bh}, source_name(i), row == 0 ? Act::PreviewSrc : Act::ProgramSrc, i,
                       std::string(row == 0 ? "pvw." : "pgm.") + lower(source_name(i)), lit);
            }
            y += bh + m;
        }
        put(sf, m, y, "TRANSITION", kDim);
        y += (text ? sf.line_height() : 12) + m / 2;
        const std::uint32_t tw = (VW - 4 * m) / 3;
        button({m, y, tw, bh}, "CUT", Act::Cut, 0, "cut");
        button({2 * m + tw, y, tw, bh}, "AUTO", Act::Auto, 0, "auto");
        button({3 * m + 2 * tw, y, tw, bh}, "WIPE", Act::Wipe, 0, "wipe");
        y += bh + m;
        const std::uint32_t kw = (VW - 3 * m) / 2;
        button({m, y, kw, bh}, std::string("LOWER THIRD ") + (st.lower_third ? "ON" : "OFF"), Act::L3Toggle, 0, "l3",
               st.lower_third ? std::optional<Colour>(Colour{180, 110, 0, 255}) : std::nullopt);
        button({2 * m + kw, y, kw, bh}, std::string("CRAWL ") + (st.crawl ? "ON" : "OFF"), Act::CrawlToggle, 0, "crawl",
               st.crawl ? std::optional<Colour>(Colour{180, 110, 0, 255}) : std::nullopt);
        break;
    }

    case App::Graphics: {
        std::uint32_t y = m;
        const std::uint32_t lbl = text ? sf.line_height() : 12;
        const std::uint32_t bw = std::max(90u, VW / 5);
        const std::uint32_t fw = VW > 2 * m + bw + m ? VW - 3 * m - bw : VW;
        put(bf, m, y, "Lower third", kText);
        y += (text ? bf.line_height() : 14) + m / 2;
        put(sf, m, y, "Name", kDim);
        y += lbl + 2;
        field({m, y, fw, bh}, L3Name, "Name");
        button({2 * m + fw, y, bw, bh}, "Update", Act::L3Update, 0, "l3.update");
        y += bh + m / 2;
        put(sf, m, y, "Title", kDim);
        y += lbl + 2;
        field({m, y, fw, bh}, L3Title, "Title");
        button({2 * m + fw, y, bw, bh}, st.lower_third ? "Hide" : "Show", Act::L3Toggle, 0, "l3.toggle",
               st.lower_third ? std::optional<Colour>(Colour{180, 110, 0, 255}) : std::nullopt);
        y += bh + m;
        put(bf, m, y, "Crawl", kText);
        y += (text ? bf.line_height() : 14) + m / 2;
        field({m, y, fw, bh}, CrawlText, "Crawl text");
        button({2 * m + fw, y, bw, bh}, "Update", Act::CrawlUpdate, 0, "crawl.update");
        y += bh + m / 2;
        button({2 * m + fw, y, bw, bh}, st.crawl ? "Hide" : "Show", Act::CrawlToggle, 0, "crawl.toggle",
               st.crawl ? std::optional<Colour>(Colour{180, 110, 0, 255}) : std::nullopt);
        put(sf, m, y + (bh - lbl) / 2, "Enter updates, Esc leaves the box", kFaint);
        y += bh + m;
        // What air looks like with them.
        if (VH > y + m + 40) {
            const std::uint32_t ah = VH - y - m;
            std::uint32_t aw = std::min(VW - 2 * m, (ah - (text ? sf.line_height() + 6 : 14)) * 16 / 9);
            picture({(VW - aw) / 2, y, aw, ah}, sw.program(), "PROGRAM", kRed);
        }
        break;
    }

    case App::BrowserInputs: {
        std::uint32_t browser_src = n;
        for (std::uint32_t i = 0; i < n; ++i)
            if (source_name(i) == "BROWSER")
                browser_src = i;
        std::uint32_t y = m;
        if (browser_src == n) {
            put(uf, m, y, "The browser input is off on this machine.", kDim);
            break;
        }
        put(bf, m, y, "BROWSER  (source " + std::to_string(browser_src + 1) + ")", kText);
        y += (text ? bf.line_height() : 14) + m / 2;
        put(sf, m, y, "Status: " + st.browser, st.browser.rfind("running", 0) == 0 ? kGreen : kAccent);
        y += (text ? sf.line_height() : 12) + m;
        const std::uint32_t bw = std::max(90u, VW / 6);
        const std::uint32_t fw = VW > 4 * m + 2 * bw ? VW - 4 * m - 2 * bw : VW;
        field({m, y, fw, bh}, BrowserUrl, "Address of the page");
        button({2 * m + fw, y, bw, bh}, "Load", Act::BrowserLoad, 0, "load");
        button({3 * m + fw + bw, y, bw, bh}, "Reload", Act::BrowserReload, 0, "reload");
        y += bh + m;
        const bool pvw = st.preview == browser_src, pgm = st.program == browser_src;
        button({m, y, std::max(140u, VW / 3), bh}, pvw ? "On preview" : "Put on preview", Act::BrowserPreview, browser_src,
               "preview", pvw ? std::optional<Colour>(Colour{20, 120, 52, 255}) : std::nullopt);
        if (pgm)
            put(sf, 2 * m + std::max(140u, VW / 3), y + (bh - (text ? sf.line_height() : 12)) / 2, "ON AIR", kRed);
        y += bh + m;
        if (VH > y + m + 40)
            picture({m, y, VW - 2 * m, VH - y - m}, sw.source(browser_src), "BROWSER",
                    pgm ? kRed : pvw ? kGreen : kBorderOff);
        break;
    }

    case App::WebPage: {
        std::uint32_t y = m;
        const std::uint32_t bw = std::max(80u, VW / 8);
        const std::uint32_t uw = std::max(150u, VW / 4);
        const std::uint32_t fw = VW > 4 * m + bw + uw ? VW - 4 * m - bw - uw : VW;
        field({m, y, fw, bh}, WebUrl, "Type an address, then Enter");
        button({2 * m + fw, y, bw, bh}, "Go", Act::WebGo, 0, "go");
        button({3 * m + fw + bw, y, uw, bh}, "Use as browser input", Act::WebToInput, 0, "to-input");
        y += bh + m / 2;
        put(sf, m, y, cfg_.web ? web_->status : "The web page window is off on this machine.", kDim);
        y += (text ? sf.line_height() : 12) + m / 2;
        const core::Rect area{m, y, VW - 2 * m, VH > y + m ? VH - y - m : 0};
        if (web_->last)
            blit_scaled(*web_->last, v, area);
        else
            gfx::fill_rect_bgra(v, area, {255, 255, 255, 255});
        frame_rect(v, area, 1, kBorderOff);
        break;
    }

    case App::Cast: {
        std::uint32_t y = m;
        const std::uint32_t sbw = std::max(150u, VW / 4);
        put(sf, m, y + (bh - (text ? sf.line_height() : 12)) / 2, st.cast, kDim);
        button({VW > sbw + m ? VW - sbw - m : 0, y, sbw, bh}, st.cast_scanning ? "Searching..." : "Search again",
               Act::CastScan, 0, "scan");
        y += bh + m;
        gfx::fill_rect_bgra(v, {m, y, VW > 2 * m ? VW - 2 * m : 0, 1}, {34, 37, 48, 255});
        y += m;
        cast_ids_.clear();
        if (st.screens.empty()) {
            put(uf, m, y, "No screens found yet.", kText);
            y += (text ? uf.line_height() : 14) + m / 2;
            put(sf, m, y, "Smart TVs and Chromecasts show up here when they are on and on this network.", kDim);
            break;
        }
        const std::uint32_t lh = text ? sf.line_height() : 12;
        const std::uint32_t rh = std::max(bh + m, (text ? bf.line_height() : 14) + 2 * lh + m);
        const std::uint32_t cbw = std::max(90u, VW / 7);
        for (const CastScreen& sc : st.screens) {
            if (y + rh > VH)
                break;
            const std::uint32_t row = std::uint32_t(cast_ids_.size());
            cast_ids_.push_back(sc.id);
            put(bf, m, y, sc.name, kText);
            std::string about = sc.kind;
            if (!sc.model.empty() && sc.model != sc.name && sc.model != sc.kind)
                about += "  " + sc.model;
            about += "  " + sc.address;
            put(sf, m, y + (text ? bf.line_height() : 14), about, kDim);
            if (!sc.state.empty()) {
                const Colour c = sc.state == "playing" ? kGreen : sc.state.rfind("failed", 0) == 0 ? kAccent : kText;
                put(sf, m, y + (text ? bf.line_height() : 14) + lh, sc.state, c);
            }
            button({VW > cbw + m ? VW - cbw - m : 0, y + (rh - m - bh) / 2, cbw, bh}, sc.casting ? "Stop" : "Cast",
                   Act::CastToggle, row * 2 + (sc.casting ? 1u : 0u), "cast." + std::to_string(row),
                   sc.casting ? std::optional<Colour>(Colour{200, 110, 30, 255}) : std::nullopt);
            y += rh;
            gfx::fill_rect_bgra(v, {m, y - m / 2, VW > 2 * m ? VW - 2 * m : 0, 1}, {34, 37, 48, 255});
        }
        break;
    }

    case App::Grid: {
        Sched& S = *sc_;
        S.replan();
        const std::uint32_t lh = text ? sf.line_height() : 12;
        auto fit = [&](gfx::TextRenderer& t, std::string str, std::uint32_t room) {
            if (!text)
                return str;
            while (!str.empty() && t.measure(str) > room) {
                str.pop_back();
                while (!str.empty() && (static_cast<unsigned char>(str.back()) & 0xC0) == 0x80)
                    str.pop_back();
            }
            return str;
        };
        // Header: the week and the buttons that move it.
        std::uint32_t y = m;
        const std::uint32_t nb = std::max(44u, bh * 3 / 2), tb = (text ? uf.measure("This week") : 80) + 2 * m;
        put(bf, m, y + (bh - (text ? bf.line_height() : 14)) / 2,
            "Week of " + day_text(S.monday) + " " + std::to_string(S.monday.year), kText);
        if (VW > nb * 2 + tb + 3 * m) {
            std::uint32_t x = VW - m - nb;
            button({x, y, nb, bh}, ">", Act::GridWeek, 2, "next");
            x -= tb + m / 2;
            button({x, y, tb, bh}, "This week", Act::GridWeek, 1, "this week");
            x -= nb + m / 2;
            button({x, y, nb, bh}, "<", Act::GridWeek, 0, "back");
        }
        y += bh + m;
        // The bottom: recipes to paint with, tools, and a status line.
        const std::uint32_t bottom = 2 * bh + lh + 3 * m;
        const std::uint32_t lw = (text ? sf.measure("00:00") : 30) + m;
        const std::uint32_t gx = m + lw;
        const std::uint32_t gw = VW > gx + m ? VW - gx - m : 0;
        const std::uint32_t cw = gw / 7;
        const std::uint32_t hh = lh + m / 2;
        const std::uint32_t avail = VH > y + bottom + hh ? VH - y - bottom - hh : 0;
        const std::uint32_t rh = avail / 24;
        const bool this_week = S.monday == monday_of(S.today);
        std::tm now{};
        {
            const std::time_t t = std::time(nullptr);
            localtime_r(&t, &now);
        }
        if (rh < 5 || cw < 20) {
            put(uf, m, y, "Make this window bigger to see the grid.", kDim);
            break;
        }
        for (int d = 0; d < 7; ++d) {
            const sched::Date day = sched::civil_from_days(sched::days_from_civil(S.monday) + d);
            const bool is_today = day == S.today;
            put(sf, gx + std::uint32_t(d) * cw + 4, y, fit(sf, day_text(day), cw - 6), is_today ? kAccent : kDim);
        }
        const std::uint32_t gy = y + hh;
        for (int h = 0; h < 24; ++h) {
            const std::uint32_t ry = gy + std::uint32_t(h) * rh;
            if (rh >= lh || h % 3 == 0) {
                char b[8];
                std::snprintf(b, sizeof b, "%02d:00", h);
                put(sf, m, ry + (rh > lh ? (rh - lh) / 2 : 0), b, kFaint);
            }
            for (int d = 0; d < 7; ++d) {
                const core::Rect c{gx + std::uint32_t(d) * cw, ry, cw - 1, rh - 1};
                const sched::Hour* hr = S.at(d, h);
                const sched::Recipe* r = hr ? S.s.recipe(hr->recipe) : nullptr;
                gfx::fill_rect_bgra(v, c, r ? shade(rgb(r->colour), 62) : Colour{30, 33, 43, 255});
                if (r && rh >= lh + 2) {
                    // A run of the same recipe shows its name once.
                    const sched::Hour* above = h > 0 ? S.at(d, h - 1) : nullptr;
                    if (!above || above->recipe != hr->recipe)
                        put(sf, c.x + 4, c.y + (rh - lh) / 2,
                            fit(sf, r->title.empty() ? r->name : r->title, c.w > 14 ? c.w - 14 : 0), kText);
                }
                const bool trouble = hr && ((!hr->recipe.empty() && !r) || hr->gap > 30'000);
                if (trouble) {
                    const std::uint32_t q = std::max(4u, std::min(rh / 3, 8u));
                    gfx::fill_rect_bgra(v, {c.x + c.w - q - 2, c.y + 2, q, q}, kRed);
                }
                if (this_week && d == sched::weekday(S.today) && h == now.tm_hour && !cfg_.today)
                    frame_rect(v, c, 1, kText);
                if (d == S.dow && h == S.hour)
                    frame_rect(v, c, 2, kAccent);
                hot(c, Act::GridCell, std::uint32_t(d * 24 + h),
                    "cell." + std::to_string(d) + "." + std::to_string(h));
            }
        }
        y = gy + 24 * rh + m;
        // Recipes: a click puts the recipe in the picked hour, then moves down.
        {
            std::uint32_t x = m;
            const auto names = S.names();
            for (std::size_t i = 0; i < names.size(); ++i) {
                const sched::Recipe& r = S.s.recipes.at(names[i]);
                const std::string label = r.title.empty() ? r.name : r.title;
                const std::uint32_t bw2 = (text ? uf.measure(label) : 60) + 2 * m;
                if (x + bw2 > VW)
                    break;
                button({x, y, bw2, bh}, label, Act::GridPaint, std::uint32_t(i), "paint." + r.name,
                       shade(rgb(r.colour), names[i] == S.recipe ? 100 : 55));
                if (names[i] == S.recipe)
                    frame_rect(v, {x, y, bw2, bh}, 2, kText);
                x += bw2 + m / 2;
            }
        }
        y += bh + m / 2;
        {
            struct Tool {
                const char* label;
                Act act;
                const char* key;
            };
            const Tool tools[] = {{"Copy day", Act::GridCopyDay, "copy"},   {"Paste day", Act::GridPasteDay, "paste"},
                                  {"Fill empty", Act::GridFill, "fill"},    {"Clear hour", Act::GridClear, "clear"},
                                  {"Hour log", Act::OpenHourLog, "hour log"},
                                  {S.unsaved ? "Save *" : "Save", Act::SchedSave, "save"}};
            std::uint32_t x = m;
            for (const auto& [label, act, key] : tools) {
                const std::uint32_t bw2 = (text ? uf.measure(label) : 60) + 2 * m;
                if (x + bw2 > VW)
                    break;
                button({x, y, bw2, bh}, label, act, 0, key);
                x += bw2 + m / 2;
            }
        }
        y += bh + m / 2;
        std::string line = S.status;
        if (const sched::Hour* hr = S.at(S.dow, S.hour)) {
            char b[16];
            std::snprintf(b, sizeof b, "%02d:00", S.hour);
            const sched::Date day = sched::civil_from_days(sched::days_from_civil(S.monday) + S.dow);
            line = day_text(day) + " " + b + ": " +
                   (hr->recipe.empty() ? std::string("nothing scheduled")
                                       : hr->recipe + ", " + std::to_string(hr->items.size()) + " items, " +
                                             sched::clock_text(hr->gap) + " left") +
                   "   " + S.status;
        }
        put(sf, m, y, fit(sf, line, VW > 2 * m ? VW - 2 * m : 0), kDim);
        break;
    }

    case App::HourLog: {
        Sched& S = *sc_;
        const sched::Hour* hr = S.at(S.dow, S.hour);
        const std::uint32_t lh = text ? sf.line_height() : 12;
        const sched::Date day = sched::civil_from_days(sched::days_from_civil(S.monday) + S.dow);
        const sched::Recipe* r = hr ? S.s.recipe(hr->recipe) : nullptr;
        char hb[16];
        std::snprintf(hb, sizeof hb, "%02d:00", S.hour);
        std::uint32_t y = m;
        put(bf, m, y, day_text(day) + "  " + hb + "  " + (r ? (r->title.empty() ? r->name : r->title) : "Nothing scheduled"),
            kText);
        y += (text ? bf.line_height() : 14) + m / 2;
        if (!hr || hr->items.empty()) {
            put(sf, m, y, hr && !hr->warnings.empty() ? hr->warnings.front() : "Pick an hour in the week grid.", kDim);
            break;
        }
        put(sf, m, y,
            "Recipe " + hr->recipe + ", " + std::to_string(hr->cycles) + (hr->cycles == 1 ? " turn" : " turns") +
                ", " + std::to_string(hr->items.size()) + " items",
            kDim);
        y += lh + m;
        const std::uint32_t tx = m + 8, lx = tx + (text ? sf.measure("00:00:00") : 50) + m;
        const std::uint32_t nx = lx + (text ? sf.measure("00:00") : 40) + 2 * m;
        const std::uint32_t kx = VW > m + (text ? sf.measure("program") : 50) + m ? VW - m - (text ? sf.measure("program") : 50) : nx;
        const std::uint32_t rowh = lh + std::max(2u, m / 3);
        const std::uint32_t foot = lh * std::uint32_t(1 + std::min<std::size_t>(hr->warnings.size(), 2)) + 2 * m;
        std::size_t shown = 0;
        for (const sched::Item& it : hr->items) {
            if (y + rowh + foot + lh > VH)
                break;
            char tb[32];
            std::snprintf(tb, sizeof tb, "%02d:%02d:%02d", S.hour, int(it.start / 60000 % 60), int(it.start / 1000 % 60));
            const Colour strip = it.part >= 0 && r ? rgb(r->colour) : kFaint;
            gfx::fill_rect_bgra(v, {m, y + 1, 4, rowh - 2}, strip);
            put(sf, tx, y, tb, kDim);
            put(sf, lx, y, sched::clock_text(it.length), kDim);
            std::string title = it.asset->title;
            while (text && !title.empty() && nx + sf.measure(title) + m > kx)
                title.pop_back();
            put(sf, nx, y, title, it.part >= 0 ? kText : kDim);
            put(sf, kx, y, it.asset->category, kFaint);
            y += rowh;
            ++shown;
        }
        if (shown < hr->items.size()) {
            put(sf, nx, y, "+" + std::to_string(hr->items.size() - shown) + " more", kFaint);
            y += rowh;
        }
        y = std::max(y + m / 2, VH > foot ? VH - foot : 0);
        put(sf, m, y,
            "Filled " + sched::clock_text(hr->filled) + "   " + sched::clock_text(hr->gap) + " left before the hour",
            hr->gap > 30'000 ? kAccent : kGreen);
        y += lh;
        for (std::size_t i = 0; i < hr->warnings.size() && i < 2; ++i, y += lh)
            put(sf, m, y, hr->warnings[i], kAccent);
        break;
    }

    case App::Recipes: {
        Sched& S = *sc_;
        const std::uint32_t lh = text ? sf.line_height() : 12;
        const auto names = S.names();
        const std::uint32_t lw = std::max(150u, VW * 3 / 10);
        std::uint32_t y = m;
        for (std::size_t i = 0; i < names.size(); ++i) {
            if (y + bh > VH)
                break;
            const sched::Recipe& rc = S.s.recipes.at(names[i]);
            const bool on = names[i] == S.recipe;
            button({m, y, lw, bh}, rc.title.empty() ? rc.name : rc.title, Act::RecipePick, std::uint32_t(i),
                   "pick." + rc.name, on ? std::optional<Colour>(shade(rgb(rc.colour), 80)) : std::nullopt);
            gfx::fill_rect_bgra(v, {m, y, 5, bh}, rgb(rc.colour));
            y += bh + m / 2;
        }
        sched::Recipe* r = S.picked();
        const std::uint32_t x0 = m + lw + 2 * m;
        if (!r || x0 + 100 > VW)
            break;
        const std::uint32_t rw = VW - x0 - m;
        y = m;
        put(bf, x0, y, r->title.empty() ? r->name : r->title, kText);
        y += (text ? bf.line_height() : 14) + m / 3;
        put(sf, x0, y, "Grid name " + r->name + (r->fill.empty() ? std::string(", no fill") : ", filled with " + r->fill),
            kDim);
        y += lh + m;
        const std::uint32_t sb = std::max(30u, bh);
        put(uf, x0, y + (bh - (text ? uf.line_height() : 14)) / 2,
            r->cycles == 0 ? std::string("Repeat until the hour is full") : "Repeat " + std::to_string(r->cycles) +
                                                                              (r->cycles == 1 ? " time" : " times"),
            kText);
        if (rw > 2 * sb + m) {
            button({x0 + rw - 2 * sb - m / 2, y, sb, bh}, "-", Act::TurnsLess, 0, "turns less");
            button({x0 + rw - sb, y, sb, bh}, "+", Act::TurnsMore, 0, "turns more");
        }
        y += bh + m;
        for (std::size_t j = 0; j < r->parts.size(); ++j) {
            if (y + bh > VH)
                break;
            const sched::Part& p = r->parts[j];
            const char* kind = p.kind == sched::PartKind::Category ? "" : p.kind == sched::PartKind::Folder ? "folder " : "asset ";
            std::string label = std::to_string(j + 1) + ".  " + std::to_string(p.count) + " x " + kind + p.value;
            if (p.target > 0)
                label += ", about " + sched::clock_text(p.target);
            gfx::fill_rect_bgra(v, {x0, y, rw, bh}, {30, 33, 43, 255});
            put(uf, x0 + m / 2, y + (bh - (text ? uf.line_height() : 14)) / 2, label, kText);
            if (rw > 3 * sb + m) {
                const std::string k = "part." + std::to_string(j);
                button({x0 + rw - 3 * sb - m, y, sb, bh}, "-", Act::PartLess, std::uint32_t(j), k + ".less");
                button({x0 + rw - 2 * sb - m / 2, y, sb, bh}, "+", Act::PartMore, std::uint32_t(j), k + ".more");
                button({x0 + rw - sb, y, sb, bh}, "\xE2\x9C\x95", Act::PartDrop, std::uint32_t(j), k + ".drop");
            }
            y += bh + m / 3;
        }
        y += m;
        put(sf, x0, y, "Add a part:", kDim);
        y += lh + m / 3;
        std::uint32_t x = x0;
        const auto cats = S.s.library.categories();
        for (std::size_t i = 0; i < cats.size(); ++i) {
            const std::uint32_t bw2 = (text ? uf.measure(cats[i]) : 50) + 2 * m;
            if (x + bw2 > VW) {
                x = x0;
                y += bh + m / 3;
            }
            if (y + bh > VH)
                break;
            button({x, y, bw2, bh}, cats[i], Act::PartAdd, std::uint32_t(i), "add." + cats[i]);
            x += bw2 + m / 3;
        }
        break;
    }

    case App::StarEdit: {
        detail::StarEdit& E = *se_;
        const edit::Project& P = E.editor.project();
        const edit::Format& F = P.format;
        const std::uint32_t lh = text ? sf.line_height() : 12;
        auto clip_name = [&](const edit::Clip& c) {
            if (c.card)
                return c.card->text.empty() ? std::string(c.card->style) : c.card->text;
            if (!c.label.empty())
                return c.label;
            const edit::Media* md = P.find_media(c.media);
            return md ? md->name : c.media;
        };

        // Tool bar.
        struct Tool {
            std::string label;
            std::uint32_t what;
            const char* key;
        };
        const Tool tools[] = {
            {E.rate == 0 ? "Play" : "Stop", 12, "play"}, {"Save", 0, "save"},        {"Render", 13, "render"},
            {"Render for air", 14, "render_air"},        {"Captions", 15, "captions"}, {"Undo", 1, "undo"},
            {"Redo", 2, "redo"},                          {"Split", 3, "split"},      {"Cut all", 4, "razor"},
            {"Delete", 5, "delete"},                      {"Ripple delete", 6, "ripple"}, {"Title", 7, "title"},
            {"Lower third", 8, "lower"},                  {"Marker", 9, "marker"},
            {E.snap ? "Snap on" : "Snap off", 10, "snap"}, {"Fit", 11, "fit"},
        };
        std::uint32_t x = m;
        for (const Tool& t : tools) {
            const std::uint32_t bw = (text ? uf.measure(t.label) : 60) + 2 * m;
            if (x + bw > VW - m)
                break;
            button({x, m, bw, bh}, t.label, Act::EditBtn, t.what, std::string("btn.") + t.key,
                   t.what == 10 && E.snap ? std::optional<Colour>(Colour{70, 60, 20, 255}) : std::nullopt);
            x += bw + m / 2;
        }
        const std::uint32_t top = m + bh + m;
        const std::uint32_t status_h = lh + m;
        if (VH < top + status_h + 80)
            break;
        const std::uint32_t body = VH - top - status_h;
        const std::uint32_t tl_h = body * 46 / 100;
        const std::uint32_t tl_y = top + body - tl_h;
        const std::uint32_t mid_h = tl_h + m < body ? body - tl_h - m : 0;
        const std::uint32_t left_w = std::max(140u, VW * 21 / 100);
        const std::uint32_t right_w = std::max(180u, VW * 26 / 100);

        // Media list, with the path box under it.
        {
            put(bf, m, top, "Media", kText);
            std::uint32_t y = top + (text ? bf.line_height() : 14) + m / 2;
            const std::uint32_t row = lh + m / 2;
            const std::uint32_t foot = 2 * bh + m;
            for (std::size_t i = 0; i < P.media.size(); ++i) {
                if (y + row + foot > top + mid_h)
                    break;
                const bool on = i == E.picked_media;
                const core::Rect r{m, y, left_w - m, row};
                gfx::fill_rect_bgra(v, r, on ? Colour{58, 50, 22, 255} : (i % 2 ? Colour{26, 28, 37, 255} : kClient));
                const edit::Media& md = P.media[i];
                const char* kind = md.kind == edit::MediaKind::Audio ? "sound" : md.kind == edit::MediaKind::Image ? "picture" : "video";
                put(sf, m + m / 2, y + m / 4, clip_text(sf, md.name, left_w - m * 3 - (text ? sf.measure(kind) : 40)), on ? kText : kDim);
                if (text)
                    put(sf, left_w - sf.measure(kind) - m / 2, y + m / 4, kind, kFaint);
                hot(r, Act::EditMedia, std::uint32_t(i), "media." + std::to_string(i));
                y += row;
            }
            if (P.media.empty())
                put(sf, m, y, "Type a path below and press Add", kFaint);
            const std::uint32_t fy = top + mid_h - foot;
            if (fy > top) {
                field({m, fy, left_w - m, bh}, EditPath, "Path to a clip, picture or .starproj");
                const std::uint32_t half = (left_w - m - m / 2) / 2;
                button({m, fy + bh + m, half, bh}, "Add / open", Act::EditBtn, 31, "btn.open");
                button({m + half + m / 2, fy + bh + m, half, bh}, "To timeline", Act::EditBtn, 32, "btn.place");
            }
        }

        // Preview: what the viewer sees at the playhead.
        const std::uint32_t pv_x0 = left_w + m;
        const std::uint32_t pv_room_w = VW > left_w + right_w + 3 * m ? VW - left_w - right_w - 3 * m : 0;
        const std::uint32_t tc_h = (text ? bf.line_height() : 14) + m / 2;
        const std::uint32_t pv_room_h = mid_h > tc_h ? mid_h - tc_h : 0;
        if (pv_room_w > 40 && pv_room_h > 30) {
            std::uint32_t pw = pv_room_w, ph = std::uint32_t(std::uint64_t(pw) * F.height / std::uint32_t(std::max(1, F.width)));
            if (ph > pv_room_h) {
                ph = pv_room_h;
                pw = std::uint32_t(std::uint64_t(ph) * F.width / std::uint32_t(std::max(1, F.height)));
            }
            const core::Rect pr{pv_x0 + (pv_room_w - pw) / 2, top, pw, ph};
            gfx::fill_rect_bgra(v, pr, {0, 0, 0, 255});
            const std::uint32_t big_px = std::max(12u, ph / 9);
            if (!f_->big || f_->big_px != big_px) {
                f_->big = std::make_unique<gfx::TextRenderer>(gfx::default_font_path(), big_px);
                f_->big_px = big_px;
            }
            auto& gf = *f_->big;
            for (std::size_t t = 0; t < P.tracks.size(); ++t) {
                const edit::Track& tr = P.tracks[t];
                if (tr.mute || edit::is_audio(tr.kind))
                    continue;
                const edit::Clip* c = P.clip_at(int(t), E.playhead);
                if (!c)
                    continue;
                if (!c->card) {
                    // Pictures come from the media reader; until then the
                    // preview names what is on air at this point.
                    gfx::fill_rect_bgra(v, {pr.x, pr.y, pr.w, pr.h}, {24, 30, 44, 255});
                    put(uf, pr.x + m, pr.y + m, clip_text(uf, clip_name(*c), pr.w - 2 * m), kText);
                    put(sf, pr.x + m, pr.y + m + lh + m / 2,
                        "source " + edit::timecode(c->source_at(E.playhead), F), kDim);
                    continue;
                }
                const edit::Card& cd = *c->card;
                const Colour bg = rgb(cd.colour);
                if (cd.style == "lower-third" || cd.style == "caption") {
                    const std::uint32_t bh3 = ph / 5;
                    const core::Rect bar{pr.x + pw / 20, pr.y + ph - bh3 - ph / 12, pw * 7 / 10, bh3};
                    gfx::fill_rect_bgra(v, bar, cd.style == "caption" ? Colour{0, 0, 0, 255} : bg);
                    gfx::fill_rect_bgra(v, {bar.x, bar.y, std::max(4u, pw / 160), bar.h}, kAccent);
                    if (gf.ok()) {
                        gf.draw(v, std::int32_t(bar.x + pw / 40), std::int32_t(bar.y + bar.h / 2), clip_text(gf, cd.text, bar.w - pw / 20), kText);
                        if (!cd.sub.empty())
                            put(uf, bar.x + pw / 40, bar.y + bar.h / 2 + m / 2, clip_text(uf, cd.sub, bar.w - pw / 20), kDim);
                    }
                } else {
                    gfx::fill_rect_bgra(v, pr, bg);
                    if (cd.style != "colour" && gf.ok()) {
                        const std::string t1 = clip_text(gf, cd.text, pw - pw / 10);
                        gf.draw(v, std::int32_t(pr.x + (pw - gf.measure(t1)) / 2), std::int32_t(pr.y + ph / 2), t1, kText);
                        if (!cd.sub.empty() && text) {
                            const std::string t2 = clip_text(uf, cd.sub, pw - pw / 10);
                            put(uf, pr.x + (pw - uf.measure(t2)) / 2, pr.y + ph / 2 + m, t2, kDim);
                        }
                    }
                }
            }
            frame_rect(v, pr, 1, kBorderOff);
            std::string tc = edit::timecode(E.playhead, F) + "  /  " + edit::timecode(P.duration(), F);
            if (E.rate != 0) {
                char b[48];
                std::snprintf(b, sizeof b, "  %s%gx", E.rate < 0 ? "<< " : ">> ", std::abs(E.rate));
                tc += b;
            }
            put(bf, pr.x, top + ph + m / 4, tc, E.rate != 0 ? kGreen : kText);
            if (E.editor.dirty() && text)
                put(sf, pr.x + pr.w - sf.measure("not saved"), top + ph + m / 2, "not saved", kAccent);
        }

        // The picked clip, and the model.
        E.scene_poll();
        {
            const std::uint32_t rx = VW > right_w ? VW - right_w : 0;
            const std::uint32_t rw = right_w - m;
            std::uint32_t y = top;
            put(bf, rx, y, "Clip", kText);
            y += (text ? bf.line_height() : 14) + m / 2;
            if (const edit::Clip* c = P.find(E.selected)) {
                char speed[32];
                std::snprintf(speed, sizeof speed, "%g%%", c->speed * 100);
                const std::pair<std::string, std::string> rows[] = {
                    {"Name", clip_name(*c)},
                    {"Starts", edit::timecode(c->start, F)},
                    {"Length", edit::timecode(c->length, F)},
                    {"Speed", speed},
                    {"Comes in", std::string(edit::to_string(c->transition.kind)) +
                                     (c->fade_in ? ", fades in" : "") + (c->fade_out ? ", fades out" : "")},
                };
                for (const auto& [k, val] : rows) {
                    put(sf, rx, y, k, kDim);
                    put(sf, rx + rw / 3, y, clip_text(sf, val, rw - rw / 3), kText);
                    y += lh + m / 4;
                }
                y += m / 2;
                const char* tr[] = {"Cut", "Dissolve", "Dip", "Wipe"};
                const std::uint32_t q = (rw - 3 * (m / 3)) / 4;
                for (std::uint32_t i = 0; i < 4; ++i)
                    button({rx + i * (q + m / 3), y, q, bh}, tr[i], Act::EditBtn, 20 + i, std::string("btn.") + lower(tr[i]),
                           int(c->transition.kind) == int(i) ? std::optional<Colour>(Colour{70, 60, 20, 255}) : std::nullopt);
                y += bh + m / 3;
                const char* more[] = {"Slower", "Faster", "Fade in", "Fade out"};
                const char* mkeys[] = {"slower", "faster", "fadein", "fadeout"};
                for (std::uint32_t i = 0; i < 4; ++i)
                    button({rx + i * (q + m / 3), y, q, bh}, more[i], Act::EditBtn, 24 + i, std::string("btn.") + mkeys[i]);
                y += bh + m;
                // A clip PlayPlay Studio rendered: change the scene itself, then it re-renders in place.
                if (const auto link = edit::scene_link(*c)) {
                    put(sf, rx, y, clip_text(sf, "Scene: " + link->name + ", version " + link->state +
                                                     (E.scene_busy() ? " (re-rendering...)" : ""), rw),
                        E.scene_busy() ? kAccent : kDim);
                    y += lh + m / 3;
                    const auto& scn = edit::scene_tools();
                    for (std::uint32_t i = 0; i < scn.size(); ++i) {
                        button({rx + (i % 4) * (q + m / 3), y, q, bh}, scn[i].label, Act::EditBtn, 40 + i,
                               "btn.scene." + lower(scn[i].label));
                        if (i % 4 == 3 || i + 1 == scn.size())
                            y += bh + m / 3;
                    }
                    y += m / 2;
                }
            } else {
                put(sf, rx, y, "Click a clip on the timeline", kFaint);
                y += lh + m;
            }
            put(bf, rx, y, "Ask the model", kText);
            y += (text ? bf.line_height() : 14) + m / 2;
            const std::uint32_t ask_w = text ? uf.measure("Ask") + 2 * m : 60;
            field({rx, y, rw > ask_w + m / 2 ? rw - ask_w - m / 2 : rw, bh}, EditAsk, "Ideas, a script, what to cut...");
            button({rx + rw - ask_w, y, ask_w, bh}, E.asking() ? "..." : "Ask", Act::EditBtn, 30, "btn.ask");
            y += bh + m / 2;
            const std::string ans = E.asking() ? std::string("Waiting for an answer...") : E.answer();
            for (const std::string& line : wrap(sf, ans, rw)) {
                if (y + 2 * lh > top + mid_h)
                    break;
                put(sf, rx, y, line, kText);
                y += lh;
            }
            if (mid_h > lh)
                put(sf, rx, top + mid_h - lh, clip_text(sf, E.harness_state(), rw), kFaint);
        }

        // Timeline.
        {
            const std::uint32_t head_w = std::max(96u, VW / 11);
            const std::uint32_t tw = VW > head_w + m ? VW - head_w - m : 1;
            const std::uint32_t ruler_h = lh + m / 2;
            const std::size_t lanes = P.tracks.size();
            const std::uint32_t lane_h = lanes ? std::max(8u, (tl_h - ruler_h) / std::uint32_t(lanes)) : 1;
            if (!E.fitted)
                E.fit(tw);
            const edit::Us span = edit::Us(tw) * E.per_px;
            if (E.rate != 0 && (E.playhead > E.view_start + span * 9 / 10 || E.playhead < E.view_start))
                E.view_start = std::max<edit::Us>(0, E.playhead - span / 10);
            edit_x0_ = std::int32_t(at.x + head_w);
            edit_width_ = tw;
            edit_lanes_ = {at.x + head_w, at.y + tl_y + ruler_h, tw, lane_h * std::uint32_t(lanes)};
            edit_lane_h_ = lane_h;
            auto x_of = [&](edit::Us t) -> std::int64_t { return std::int64_t(head_w) + (t - E.view_start) / E.per_px; };

            // Ruler: a mark every second or more, so labels never touch.
            gfx::fill_rect_bgra(v, {head_w, tl_y, tw, ruler_h}, {30, 33, 44, 255});
            static const edit::Us steps[] = {edit::kSecond, 2 * edit::kSecond, 5 * edit::kSecond, 10 * edit::kSecond,
                                             30 * edit::kSecond, 60 * edit::kSecond, 300 * edit::kSecond, 600 * edit::kSecond};
            edit::Us step = steps[7];
            for (edit::Us s2 : steps)
                if (s2 / E.per_px >= std::int64_t(text ? sf.measure("00:00:00") + 2 * m : 80)) {
                    step = s2;
                    break;
                }
            for (edit::Us t = (E.view_start / step) * step; t < E.view_start + span; t += step) {
                const std::int64_t tx = x_of(t);
                if (tx < std::int64_t(head_w))
                    continue;
                gfx::fill_rect_bgra(v, {std::uint32_t(tx), tl_y + ruler_h / 2, 1, ruler_h / 2}, kFaint);
                const std::int64_t secs = t / edit::kSecond;
                char b[24];
                std::snprintf(b, sizeof b, "%02lld:%02lld:%02lld", (long long)(secs / 3600), (long long)(secs / 60 % 60),
                              (long long)(secs % 60));
                put(sf, std::uint32_t(tx) + 3, tl_y + 1, b, kDim);
            }
            if (P.in >= 0 || P.out >= 0) {
                const std::int64_t a = std::max<std::int64_t>(x_of(P.in >= 0 ? P.in : 0), head_w);
                const std::int64_t b = std::min<std::int64_t>(x_of(P.out >= 0 ? P.out : P.duration()), head_w + tw);
                if (b > a)
                    gfx::fill_rect_bgra(v, {std::uint32_t(a), tl_y + ruler_h - 3, std::uint32_t(b - a), 3}, kAccent);
            }
            for (const edit::Marker& mk : P.markers) {
                const std::int64_t mx = x_of(mk.at);
                if (mx >= std::int64_t(head_w) && mx + 6 < std::int64_t(head_w + tw))
                    gfx::fill_rect_bgra(v, {std::uint32_t(mx), tl_y, 6, ruler_h / 2}, {80, 200, 120, 255});
            }
            hot({head_w, tl_y, tw, ruler_h}, Act::EditRuler, 0, "ruler");

            for (std::size_t i = 0; i < lanes; ++i) {
                const edit::Track& tr = P.tracks[i];
                const std::uint32_t ly = tl_y + ruler_h + std::uint32_t(i) * lane_h;
                const bool on = int(i) == E.track;
                gfx::fill_rect_bgra(v, {0, ly, head_w, lane_h - 1}, on ? Colour{50, 46, 30, 255} : Colour{30, 33, 44, 255});
                put(sf, m / 2, ly + 2, tr.name, tr.mute ? kFaint : kText);
                const std::uint32_t sq = std::min(lane_h - 4, std::max(14u, lh));
                if (lane_h > sq + 2) {
                    const std::uint32_t bx = head_w - 2 * sq - m / 2;
                    gfx::fill_rect_bgra(v, {bx, ly + 2, sq, sq}, tr.mute ? kRed : kBtn);
                    put(sf, bx + 2, ly + 2, "M", kText);
                    hot({bx, ly + 2, sq, sq}, Act::EditMute, std::uint32_t(i), "mute." + std::to_string(i));
                    gfx::fill_rect_bgra(v, {bx + sq + 2, ly + 2, sq, sq}, tr.locked ? kAccent : kBtn);
                    put(sf, bx + sq + 4, ly + 2, "L", kText);
                    hot({bx + sq + 2, ly + 2, sq, sq}, Act::EditLock, std::uint32_t(i), "lock." + std::to_string(i));
                }
                gfx::fill_rect_bgra(v, {head_w, ly, tw, lane_h - 1}, i % 2 ? Colour{24, 26, 35, 255} : Colour{27, 30, 40, 255});
                hot({head_w, ly, tw, lane_h - 1}, Act::EditLane, std::uint32_t(i), "lane." + std::to_string(i));
                Colour kc{60, 110, 200, 255};
                switch (tr.kind) {
                case edit::TrackKind::Video: kc = {60, 110, 200, 255}; break;
                case edit::TrackKind::Overlay: kc = {140, 80, 200, 255}; break;
                case edit::TrackKind::Voice: kc = {50, 160, 90, 255}; break;
                case edit::TrackKind::Music: kc = {30, 150, 150, 255}; break;
                case edit::TrackKind::Effects: kc = {210, 120, 40, 255}; break;
                }
                if (tr.mute)
                    kc = shade(kc, 45);
                for (const edit::Clip& c : tr.clips) {
                    edit::Us start = c.start;
                    std::uint32_t row_y = ly;
                    const bool dragging = drag_ == Drag::Clip && drag_clip_ == c.id;
                    if (dragging) {
                        start += std::int64_t(px_ - grab_x_) * E.per_px;
                        const int dy = (py_ - grab_y_) / std::max<std::int32_t>(1, std::int32_t(lane_h));
                        const int to = std::clamp(int(i) + dy, 0, int(lanes) - 1);
                        row_y = tl_y + ruler_h + std::uint32_t(to) * lane_h;
                    }
                    std::int64_t cx0 = x_of(start), cx1 = x_of(start + c.length);
                    cx0 = std::max<std::int64_t>(cx0, head_w);
                    cx1 = std::min<std::int64_t>(cx1, head_w + tw);
                    if (cx1 - cx0 < 1)
                        continue;
                    // One pixel apart, so two halves of a cut show as two clips.
                    const core::Rect cr2{std::uint32_t(cx0), row_y + 1, std::uint32_t(std::max<std::int64_t>(1, cx1 - cx0 - 1)),
                                         lane_h - 3};
                    gfx::fill_rect_bgra(v, cr2, c.card ? kc : shade(kc, 80));
                    gfx::fill_rect_bgra(v, {cr2.x, cr2.y, cr2.w, std::max(2u, lane_h / 8)}, kc);
                    if (c.transition.kind != edit::TransitionKind::Cut)
                        gfx::fill_rect_bgra(v, {cr2.x, cr2.y, std::min(cr2.w, std::max(4u, lane_h / 3)), cr2.h}, {240, 240, 240, 255});
                    if (c.fade_in)
                        gfx::fill_rect_bgra(v, {cr2.x, cr2.y + cr2.h - 3, std::min(cr2.w, 8u), 3}, kFaint);
                    if (c.fade_out && cr2.w > 8)
                        gfx::fill_rect_bgra(v, {cr2.x + cr2.w - 8, cr2.y + cr2.h - 3, 8, 3}, kFaint);
                    std::string name = clip_name(c);
                    if (c.speed != 1) {
                        char b[24];
                        std::snprintf(b, sizeof b, " (%g%%)", c.speed * 100);
                        name += b;
                    }
                    if (cr2.w > 12)
                        put(sf, cr2.x + 4, cr2.y + std::max(2u, lane_h / 8) + 1, clip_text(sf, name, cr2.w - 8), kText);
                    if (c.id == E.selected || dragging)
                        frame_rect(v, cr2, 2, kAccent);
                    if (!dragging)
                        hot(cr2, Act::EditClip, std::uint32_t(c.id), "clip." + std::to_string(c.id));
                }
            }
            const std::int64_t phx = x_of(E.playhead);
            if (phx >= std::int64_t(head_w) && phx < std::int64_t(head_w + tw))
                gfx::fill_rect_bgra(v, {std::uint32_t(phx), tl_y, 2, ruler_h + lane_h * std::uint32_t(lanes)}, kRed);
        }

        // Status line, with the newest render on the right.
        std::uint32_t status_w = VW - 2 * m;
        {
            const auto jobs = rq_->jobs();
            if (!jobs.empty() && text) {
                const detail::RenderJob& j = jobs.back();
                std::string rs = "Render " + j.name + ": " + detail::to_string(j.state);
                if (j.state == detail::RenderJob::State::Running)
                    rs += " " + std::to_string(int(j.progress * 100 + 0.5)) + "%";
                else if (!j.note.empty() && j.state != detail::RenderJob::State::Done)
                    rs += " (" + j.note + ")";
                rs = clip_text(sf, rs, (VW - 2 * m) / 2);
                const std::uint32_t rw2 = sf.measure(rs);
                const Colour rc = j.state == detail::RenderJob::State::Failed ? kRed
                                  : j.state == detail::RenderJob::State::Done ? kGreen
                                                                              : kAccent;
                put(sf, VW - m - rw2, VH - status_h + m / 2, rs, rc);
                status_w = VW - 2 * m > rw2 + 2 * m ? VW - 2 * m - rw2 - 2 * m : 0;
            }
        }
        put(sf, m, VH - status_h + m / 2, clip_text(sf, E.status + "     Keys: Space J K L play, S split, C cut all, Q W trim, "
                                                           "M marker, I O in out, T title, Del delete, Ctrl+Z undo",
                                               status_w),
            kDim);
        break;
    }

    case App::SpotLab: {
        detail::SpotLab& L = *sl_;
        const spot::Job& J = L.job();
        const spot::Brief& B = J.brief();
        const std::uint32_t lh = text ? sf.line_height() : 12;
        const std::uint32_t status_h = lh + m;
        const std::uint32_t left_w = std::max(240u, VW * 44 / 100);
        const Colour lit = app_colour(App::SpotLab);
        std::uint32_t y = m;

        // The brief.
        struct Box {
            const char* label;
            int idx;
            const char* hint;
        };
        static const Box boxes[] = {
            {"Name", SpotName, "The business, show or cause"},
            {"Headline", SpotHeadline, "The one line that sums it up"},
            {"Points", SpotPoints, "What to say, separated by ;"},
            {"Call to action", SpotAction, "Empty: one that suits the kind"},
            {"Contact", SpotContact, "Phone, web address or place"},
        };
        const std::uint32_t lw = text ? sf.measure("Call to action") + m : 110;
        const std::uint32_t fw = left_w > lw + m ? left_w - lw - m : 40;
        for (const Box& bx : boxes) {
            put(sf, m, y + (bh > lh ? (bh - lh) / 2 : 0), bx.label, kDim);
            field({m + lw, y, fw, bh}, bx.idx, bx.hint);
            y += bh + m / 2;
        }
        y += m / 2;

        // Choices: one row of buttons each, the one in use lit.
        auto row = [&](const char* title, const std::vector<std::string>& items, const std::string& now,
                       std::uint32_t base, const std::string& key, std::uint32_t per_row) {
            const std::uint32_t count = std::uint32_t(items.size());
            for (std::uint32_t r0 = 0; r0 < count; r0 += per_row) {
                if (r0 == 0)
                    put(sf, m, y + (bh > lh ? (bh - lh) / 2 : 0), title, kDim);
                const std::uint32_t k = std::min(per_row, count - r0);
                const std::uint32_t gap = m / 3;
                const std::uint32_t bw = (fw - gap * (per_row - 1)) / per_row;
                for (std::uint32_t i = 0; i < k; ++i) {
                    const std::string& it = items[r0 + i];
                    button({m + lw + i * (bw + gap), y, bw, bh}, it, Act::SpotBtn, base + r0 + i, key + "." + it,
                           it == now ? std::optional<Colour>(lit) : std::nullopt);
                }
                y += bh + m / 3;
            }
        };
        auto names = [](auto list) {
            std::vector<std::string> out;
            for (auto x : list)
                out.emplace_back(x);
            return out;
        };
        {
            std::vector<std::string> lens;
            for (int p : spot::Limits::presets)
                lens.push_back(std::to_string(p) + " s");
            row("Length", lens, std::to_string(B.seconds) + " s", 0, "len", 4);
        }
        row("Kind", names(spot::kKinds), B.kind, 10, "kind", 4);
        row("Mood", names(spot::kMoods), B.mood, 20, "mood", 6);
        row("Picture", names(spot::kAspects), B.aspect, 40, "aspect", 4);
        row("Layout", names(spot::kLayouts), B.look.layout, 50, "layout", 3);
        {
            const std::uint32_t gap = m / 3, bw = (fw - 4 * gap) / 5;
            put(sf, m, y + (bh > lh ? (bh - lh) / 2 : 0), "Sound", kDim);
            const bool voice = B.voice.engine != "none", model = B.writer == "model";
            const bool music = B.music.source != "none";
            std::uint32_t x = m + lw;
            button({x, y, bw, bh}, voice ? "Voice on" : "Voice off", Act::SpotBtn, 60, "voice",
                   voice ? std::optional<Colour>(lit) : std::nullopt);
            x += bw + gap;
            button({x, y, bw, bh}, music ? "Music on" : "Music off", Act::SpotBtn, 62, "music",
                   music ? std::optional<Colour>(lit) : std::nullopt);
            x += bw + gap;
            button({x, y, bw, bh}, "New tune", Act::SpotBtn, 64, "tune");
            x += bw + gap;
            button({x, y, bw, bh}, B.look.dip ? "Dips" : "Cuts", Act::SpotBtn, 63, "dip");
            x += bw + gap;
            button({x, y, bw, bh}, model ? "Model writes" : "Rules write", Act::SpotBtn, 61, "writer",
                   model ? std::optional<Colour>(lit) : std::nullopt);
            y += bh + m;
        }
        {
            const std::uint32_t gap = m / 3, bw = (left_w - m - 3 * gap) / 4;
            std::uint32_t x = m;
            button({x, y, bw, bh}, L.busy() ? "Making..." : "Make it", Act::SpotBtn, 70, "make", kAccent);
            x += bw + gap;
            button({x, y, bw, bh}, "Approve", Act::SpotBtn, 71, "approve");
            x += bw + gap;
            button({x, y, bw, bh}, "Changes", Act::SpotBtn, 72, "changes");
            x += bw + gap;
            button({x, y, bw, bh}, "Add to schedule", Act::SpotBtn, 73, "air");
            y += bh + m / 3;
            x = m;
            button({x, y, bw, bh}, "Open in Star Edit", Act::SpotBtn, 74, "staredit");
            x += bw + gap;
            button({x, y, bw, bh}, "New spot", Act::SpotBtn, 75, "new");
            x += bw + gap;
            button({x, y, bw, bh}, "Next saved", Act::SpotBtn, 76, "next");
            y += bh + m;
        }
        for (const std::string& p : spot::validate(B)) {
            if (y + lh > VH - status_h)
                break;
            put(sf, m, y, clip_text(sf, "To make it: " + p, left_w), kAccent);
            y += lh;
        }

        // The stages, top to bottom, with what each one says.
        const std::uint32_t rx = left_w + 2 * m;
        const std::uint32_t rw = VW > rx + m ? VW - rx - m : 1;
        std::uint32_t ry = m;
        std::uint32_t name_w = 90;
        if (text) {
            name_w = 0;
            for (int i = 0; i < spot::kStageCount; ++i)
                name_w = std::max(name_w, bf.measure(spot::stage_label(spot::Stage(i))));
            name_w += m;
        }
        const std::uint32_t pill_w = text ? sf.measure("Blocked") + m : 70;
        const std::uint32_t run_w = std::max(60u, rw / 9);
        const std::uint32_t row_h = std::max(bh, lh + m / 2);
        for (int i = 0; i < spot::kStageCount; ++i) {
            const spot::Stage stg = spot::Stage(i);
            const spot::StageInfo in = J.info(stg);
            Colour c = kFaint;
            switch (in.state) {
            case spot::State::Done: c = kGreen; break;
            case spot::State::Ready: c = {60, 140, 230, 255}; break;
            case spot::State::Stale: c = kAccent; break;
            case spot::State::Failed: c = kRed; break;
            case spot::State::Waiting: c = {150, 80, 210, 255}; break;
            case spot::State::Void: c = {160, 70, 70, 255}; break;
            case spot::State::Blocked: c = kBtn; break;
            }
            if (i % 2 == 0)
                gfx::fill_rect_bgra(v, {rx, ry, rw, row_h}, {26, 29, 38, 255});
            put(bf, rx + m / 2, ry + (row_h > lh ? (row_h - lh) / 2 : 0), spot::stage_label(stg), kText);
            gfx::fill_rect_bgra(v, {rx + name_w, ry + row_h / 6, pill_w, row_h * 2 / 3}, c);
            std::string pill = spot::to_string(in.state);
            if (!pill.empty())
                pill[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(pill[0])));
            put(sf, rx + name_w + m / 3, ry + (row_h > lh ? (row_h - lh) / 2 : 0), pill, kText);
            const bool runnable = i >= int(spot::Stage::Script) && i <= int(spot::Stage::Finish);
            const std::uint32_t note_x = rx + name_w + pill_w + m / 2;
            const std::uint32_t note_end = rx + rw - (runnable ? run_w + m / 2 : 0);
            if (note_end > note_x)
                put(sf, note_x, ry + (row_h > lh ? (row_h - lh) / 2 : 0), clip_text(sf, in.note, note_end - note_x), kDim);
            if (runnable)
                button({rx + rw - run_w, ry + 1, run_w, row_h - 2}, "Run", Act::SpotBtn, 80 + std::uint32_t(i),
                       std::string("run.") + spot::to_string(stg));
            ry += row_h;
        }
        ry += m;

        // The scenes, as their pictures.
        const auto& scenes = J.script().scenes;
        if (scenes.empty()) {
            put(sf, rx, ry, "No script yet. Make it writes one from the brief.", kDim);
            ry += lh;
        } else {
            const auto [fw_px, fh_px] = spot::frame_size(B.aspect);
            const std::uint32_t pw = std::uint32_t(std::max(1, fw_px)), ph = std::uint32_t(std::max(1, fh_px));
            const std::uint32_t cols = pw >= ph ? 3 : 4;
            const std::uint32_t tw = (rw - (cols - 1) * m) / cols;
            const std::uint32_t th = std::uint32_t(std::uint64_t(tw) * ph / pw);
            const std::uint32_t cell_h = th + 2 * lh + m;
            for (std::size_t i = 0; i < scenes.size(); ++i) {
                const std::uint32_t cx = rx + std::uint32_t(i % cols) * (tw + m);
                const std::uint32_t cy = ry + std::uint32_t(i / cols) * cell_h;
                if (cy + th > VH - status_h)
                    break;
                gfx::Image& im = L.thumb(int(i));
                const core::Rect area{cx, cy, tw, th};
                if (!im.px.empty()) {
                    Frame f;
                    im.view(f);
                    blit_scaled(f, v, area);
                } else {
                    gfx::fill_rect_bgra(v, area, rgb(B.look.colour_a));
                    put(sf, cx + m / 2, cy + m / 2, "Not drawn yet", kDim);
                }
                frame_rect(v, area, 1, kBorderOff);
                const auto& t = J.times();
                std::string cap = std::to_string(i + 1) + ". " + scenes[i].headline;
                put(sf, cx, cy + th + m / 3, clip_text(sf, cap, tw), kText);
                if (i < t.size()) {
                    char b[32];
                    std::snprintf(b, sizeof b, "%.1f s", t[i]);
                    put(sf, cx, cy + th + m / 3 + lh, b, kFaint);
                }
            }
            const std::uint32_t used_rows = std::uint32_t((scenes.size() + cols - 1) / cols);
            ry += used_rows * cell_h;
            for (const std::string& note : J.script().notes) {
                if (ry + lh > VH - status_h)
                    break;
                put(sf, rx, ry, clip_text(sf, note, rw), kFaint);
                ry += lh;
            }
        }

        put(sf, m, VH - status_h + m / 2, clip_text(sf, L.status, VW - 2 * m), kDim);
        break;
    }

    case App::Assistant: {
        Assistant& A = *ai_;
        const std::uint32_t lh = text ? sf.line_height() : 12;
        const auto waiting = A.waiting();
        std::uint32_t y = m;
        put(bf, m, y, A.busy() ? (waiting ? "Waiting for you to allow a step" : "Working...") : "Ready",
            A.busy() ? kAccent : kDim);
        const std::string perm = std::string("On-air steps: ") + (set_.ai_on_air ? "allowed" : "ask me") +
                                 "   Trash steps: " + (set_.ai_remove ? "allowed" : "ask me");
        if (text && VW > uf.measure(perm) + 2 * m)
            put(sf, VW - m - sf.measure(perm), y + 2, perm, kFaint);
        y += (text ? bf.line_height() : 14) + m / 2;

        // The ask row at the bottom.
        const std::uint32_t ask_y = VH > bh + m ? VH - bh - m : 0;
        const std::uint32_t bw = std::max(70u, VW / 9);
        const std::uint32_t fw = VW > 4 * bw + 6 * m ? VW - 4 * bw - 6 * m : VW / 2;
        field({m, ask_y, fw, bh}, AssistAsk, "Ask the assistant to do something, then press Enter");
        button({m * 2 + fw, ask_y, bw, bh}, "Ask", Act::AssistBtn, 0, "ask", kAccent);
        button({m * 3 + fw + bw, ask_y, bw, bh}, "Stop", Act::AssistBtn, 1, "stop");
        button({m * 4 + fw + 2 * bw, ask_y, bw, bh}, "Clear", Act::AssistBtn, 2, "clear");
        button({m * 5 + fw + 3 * bw, ask_y, bw / 2 - 2, bh}, "^", Act::AssistBtn, 5, "older");
        button({m * 5 + fw + 3 * bw + bw / 2 + 2, ask_y, bw / 2 - 2, bh}, "v", Act::AssistBtn, 6, "newer");
        std::uint32_t bottom = ask_y > m ? ask_y - m : 0;

        // A step waiting for the operator.
        if (waiting) {
            const auto spec = act_->spec(waiting->action);
            const std::string what = "Allow " + waiting->action + "?  " +
                                     (spec ? spec->help + " [" + to_string(spec->risk) + "]" : std::string());
            const auto lines = wrap(sf, what + "\n" + json::dump(waiting->args), VW - 4 * m);
            const std::uint32_t ph = std::uint32_t(std::min<std::size_t>(lines.size(), 4)) * lh + bh + 3 * m;
            const std::uint32_t py = bottom > ph ? bottom - ph : 0;
            gfx::fill_rect_bgra(v, {m, py, VW - 2 * m, ph}, kField);
            frame_rect(v, {m, py, VW - 2 * m, ph}, 2, kAccent);
            std::uint32_t ly = py + m;
            for (std::size_t i = 0; i < lines.size() && i < 4; ++i, ly += lh)
                put(sf, 2 * m, ly, clip_text(sf, lines[i], VW - 4 * m), i == 0 ? kText : kDim);
            button({2 * m, ly + m / 2, bw, bh}, "Allow", Act::AssistBtn, 3, "allow", kGreen);
            button({3 * m + bw, ly + m / 2, bw, bh}, "Deny", Act::AssistBtn, 4, "deny", kRed);
            bottom = py > m ? py - m : 0;
        }

        // The conversation, newest at the bottom: lines of text and cards.
        struct Entry {
            std::string text;
            Colour c;
            json::Value card; // set for a card
            std::uint64_t n = 0;
        };
        std::vector<Entry> shown;
        for (const auto& line : A.transcript()) {
            if (line.who == "widget" && line.widget.is_object()) {
                shown.push_back({{}, kText, widget_live(line.widget), line.n});
                continue;
            }
            std::string lead;
            Colour c = kText;
            if (line.who == "you") { lead = "You: "; c = kText; }
            else if (line.who == "assistant") { lead = ""; c = kAccent; }
            else if (line.who == "action") { lead = "> "; c = kDim; }
            else if (line.who == "result") { lead = "  "; c = kFaint; }
            else if (line.who == "error") { lead = "! "; c = kRed; }
            else { lead = "- "; c = kDim; }
            for (const auto& wl : wrap(sf, lead + line.text, VW - 3 * m))
                shown.push_back({wl, c, {}, line.n});
        }
        if (shown.empty())
            shown.push_back({"Try: \"Put the lower third up with Jane Doe, Mayor\", \"What's on at 7 tonight?\", "
                             "\"Show me tomorrow's 6 PM hour\" or \"Make a storm warning crawl\".",
                             kFaint, {}, 0});
        const std::uint32_t card_w = std::min(VW > 2 * m ? VW - 2 * m : VW, std::max(360u, VW * 2 / 3));
        auto height_of = [&](Entry& e) -> std::uint32_t {
            if (!e.card.is_object())
                return lh;
            return draw_widget(v, e.card, m, 0, card_w, sw, true, at, e.n) + m / 2;
        };
        if (ai_top_ >= shown.size())
            ai_top_ = shown.empty() ? 0 : shown.size() - 1;
        // Walk up from the newest shown entry until the room runs out.
        std::size_t end = shown.size() - ai_top_;
        std::size_t first = end;
        std::uint32_t used = 0;
        const std::uint32_t room = bottom > y ? bottom - y : 0;
        while (first > 0) {
            const std::uint32_t h = height_of(shown[first - 1]);
            if (used + h > room)
                break;
            used += h;
            --first;
        }
        if (first == end && end > 0) // a card taller than the window: show it anyway, cut at the bottom
            --first;
        chat_btns_.clear();
        for (std::size_t i = first; i < end; ++i) {
            Entry& e = shown[i];
            if (e.card.is_object()) {
                y += draw_widget(v, e.card, m, y, card_w, sw, false, at, e.n) + m / 2;
            } else {
                put(sf, m, y, clip_text(sf, e.text, VW - 2 * m), e.c);
                y += lh;
            }
        }
        break;
    }

    case App::Automations: {
        const std::uint32_t lh = text ? sf.line_height() : 12;
        const auto items = auto_->list();
        std::uint32_t y = m;
        // The form: name, when, what to do.
        const std::uint32_t bw = std::max(70u, VW / 10);
        const std::uint32_t nw = VW / 5, ww = VW / 5;
        const std::uint32_t dw = VW > nw + ww + bw + 5 * m ? VW - nw - ww - bw - 5 * m : VW / 3;
        field({m, y, nw, bh}, AutoName, "Name");
        field({2 * m + nw, y, ww, bh}, AutoWhen, "every 15m / at 06:00 / on files.ingested");
        field({3 * m + nw + ww, y, dw, bh}, AutoDo, "A job for the assistant, or JSON action calls");
        button({4 * m + nw + ww + dw, y, bw, bh}, "Save", Act::AutoBtn, 0, "save", app_colour(App::Automations));
        y += bh + m / 2;
        put(sf, m, y, clip_text(sf, auto_status_, VW - 2 * m), kDim);
        y += lh + m;
        // The list.
        const std::uint32_t cw = std::max(60u, VW / 12);
        const std::uint32_t text_w = VW > 3 * cw + 6 * m ? VW - 3 * cw - 6 * m : VW / 2;
        put(sf, m, y, "NAME / WHEN / WHAT IT DOES / LAST RUN", kFaint);
        y += lh + m / 2;
        const std::uint32_t row_h = std::max(bh, 2 * lh + 4) + m / 2;
        for (std::size_t i = 0; i < items.size() && y + row_h <= VH; ++i, y += row_h) {
            const Automation& a = items[i];
            gfx::fill_rect_bgra(v, {m, y, VW - 2 * m, row_h - m / 2}, i % 2 ? kField : kBtn);
            const std::string does = a.prompt.empty() ? json::dump(a.calls) : "Assistant: " + a.prompt;
            put(uf, 2 * m, y + 2, clip_text(uf, a.name + "   " + a.when, text_w), a.on ? kText : kFaint);
            put(sf, 2 * m, y + 2 + lh, clip_text(sf, does + (a.last.empty() ? "" : "   Last: " + a.last), text_w),
                kDim);
            const std::uint32_t bx = VW - 3 * cw - 3 * m;
            const std::uint32_t by = y + (row_h - m / 2 - bh) / 2;
            const std::uint32_t row = std::uint32_t(i) * 4;
            button({bx, by, cw, bh}, a.on ? "On" : "Off", Act::AutoRow, row, "on." + a.name,
                   a.on ? std::optional<Colour>(kGreen) : std::nullopt);
            button({bx + cw + m, by, cw, bh}, "Run", Act::AutoRow, row + 1, "run." + a.name);
            button({bx + 2 * (cw + m), by, cw, bh}, "Delete", Act::AutoRow, row + 2, "delete." + a.name);
        }
        if (items.empty())
            put(sf, m, y, "None yet. The assistant can make them too: ask it \"every hour, ...\".", kFaint);
        break;
    }

    case App::Settings: {
        if (frame_ - sv_->read_frame > 120)
            refresh_settings_view();
        const SetView& sv = *sv_;
        const Colour lit = app_colour(App::Settings);
        const std::uint32_t lh = text ? sf.line_height() : 12;
        const std::uint32_t hh = text ? bf.line_height() : 14;
        const std::uint32_t gap = std::max(4u, m / 2);
        const std::uint32_t lw = std::max(110u, VW / 7);
        const std::uint32_t bw = std::max(80u, VW / 9);
        std::uint32_t y = m;
        auto heading = [&](const std::string& h) {
            put(bf, m, y, h, kText);
            y += hh + gap / 2;
        };
        auto on_off = [](bool b) { return std::string(b ? "On" : "Off"); };
        auto toggle = [&](std::uint32_t x, std::uint32_t w2, const std::string& label, bool on, std::uint32_t value,
                          const std::string& key) {
            button({x, y, w2, bh}, label + ": " + on_off(on), Act::SetBtn, value, key,
                   on ? std::optional<Colour>(shade(kGreen, 70)) : std::nullopt);
        };

        // Model keys: what is saved (last four only), a box for a new one,
        // and a button to take it out.
        heading("MODEL KEYS");
        const std::string* now[] = {&sv.openrouter, &sv.anthropic, &sv.gemini};
        const char* const who[] = {"OpenRouter", "Anthropic", "Gemini"};
        const int box[] = {SetOpenRouter, SetAnthropic, SetGemini};
        const std::uint32_t sw2 = std::max(120u, VW / 4);
        const std::uint32_t fw = VW > lw + sw2 + bw + 5 * m ? VW - lw - sw2 - bw - 5 * m : VW / 3;
        for (int i = 0; i < 3; ++i) {
            put(uf, m, y + (bh - lh) / 2, who[i], kText);
            put(sf, m + lw, y + (bh - lh) / 2, clip_text(sf, *now[i], sw2 - m), now[i]->rfind("not", 0) == 0 ? kFaint : kDim);
            field({2 * m + lw + sw2, y, fw, bh}, box[i], std::string("Paste a new ") + who[i] + " key");
            button({3 * m + lw + sw2 + fw, y, bw, bh}, "Clear", Act::SetBtn, 13 + std::uint32_t(i),
                   "clear." + lower(who[i]));
            y += bh + gap;
        }
        button({m, y, bw, bh}, "Save keys", Act::SetBtn, 0, "save_keys", lit);
        button({2 * m + bw, y, 2 * bw, bh}, "Model ladder: " + set_.ai_route, Act::SetBtn, 1, "route");
        put(sf, 3 * m + 3 * bw, y + (bh - lh) / 2,
            clip_text(sf, "Star Edit, Spot Lab and the assistant all use these.", VW > 4 * m + 3 * bw ? VW - 4 * m - 3 * bw : 0),
            kFaint);
        y += bh + m;

        // What the assistant (and automations) may do without asking.
        heading("ASSISTANT");
        const std::uint32_t tw2 = VW > 3 * m ? (VW - 3 * m) / 2 : VW;
        toggle(m, tw2, "Put things on air without asking", set_.ai_on_air, 2, "ai_on_air");
        toggle(2 * m + tw2, tw2, "Remove things without asking", set_.ai_remove, 3, "ai_remove");
        y += bh + m;

        heading("CLOCK AND ALERTS");
        const std::uint32_t cw = std::max(90u, VW / 7);
        toggle(m, cw, "24-hour", set_.clock_24h, 4, "clock_24h");
        toggle(2 * m + cw, cw, "Seconds", set_.clock_seconds, 5, "clock_seconds");
        toggle(3 * m + 2 * cw, cw, "Date", set_.clock_date, 6, "clock_date");
        y += bh + gap;
        const std::uint32_t sb = bh + gap;
        auto wide = [&](const std::string& t2) { return (text ? uf.measure(t2) : std::uint32_t(8 * t2.size())) + m; };
        const std::string cpu_l = "CPU alert at " + std::to_string(set_.cpu_alert_pct) + "%";
        const std::string disk_l = "Disk alert at " + std::to_string(set_.disk_alert_pct) + "% full";
        const std::uint32_t cl = std::max(wide("CPU alert at 100%"), wide(cpu_l));
        put(uf, m, y + (bh - lh) / 2, cpu_l, kText);
        button({m + cl, y, sb, bh}, "-", Act::SetBtn, 7, "cpu_down");
        button({2 * m + cl + sb, y, sb, bh}, "+", Act::SetBtn, 8, "cpu_up");
        const std::uint32_t dx = 4 * m + cl + 2 * sb;
        const std::uint32_t dl = std::max(wide("Disk alert at 100% full"), wide(disk_l));
        put(uf, dx, y + (bh - lh) / 2, disk_l, kText);
        button({dx + dl, y, sb, bh}, "-", Act::SetBtn, 9, "disk_down");
        button({dx + dl + m + sb, y, sb, bh}, "+", Act::SetBtn, 10, "disk_up");
        y += bh + m;

        // The mesh: what this box calls itself, and where it checks in.
        heading("MESH");
        const std::uint32_t mw = VW > 6 * m + bw ? (VW - 6 * m - bw) / 4 : VW / 5;
        auto now_or = [](const std::string& label, const std::string& val) {
            return label + (val.empty() ? " (not set)" : ": " + val);
        };
        field({m, y, mw, bh}, SetMeshName, now_or("Name", sv.mesh_name));
        field({2 * m + mw, y, mw, bh}, SetMeshBridge, now_or("Bridge", sv.mesh_bridge));
        field({3 * m + 2 * mw, y, mw, bh}, SetMeshHub, now_or("Hub", sv.mesh_hub));
        field({4 * m + 3 * mw, y, mw, bh}, SetMeshToken, "Token: " + sv.mesh_token);
        button({5 * m + 4 * mw, y, bw, bh}, "Save mesh", Act::SetBtn, 11, "save_mesh", lit);
        y += bh + gap;
        // Joining in one step: paste another box's join code, or show this one's.
        {
            const std::uint32_t jw = VW > 5 * m + 3 * bw ? VW - 5 * m - 3 * bw : VW / 3;
            field({m, y, jw, bh}, SetMeshJoin, "Paste a join code from a box already on the mesh");
            button({2 * m + jw, y, bw, bh}, "Join", Act::SetBtn, 16, "join_mesh", lit);
            button({3 * m + jw + bw, y, bw, bh}, "Show join code", Act::SetBtn, 17, "show_join_code");
            button({4 * m + jw + 2 * bw, y, bw, bh}, "Sync now", Act::SetBtn, 18, "sync_now");
            y += bh + gap;
            const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now().time_since_epoch())
                                    .count();
            if (!sv.join_code.empty() && now_ms < sv.join_code_until) {
                put(sf, m, y, clip_text(sf, "Join code: " + sv.join_code, VW - 2 * m), kText);
                y += lh + gap;
            } else if (!sv.join_code.empty()) {
                sv_->join_code.clear();
            }
            // Boxes saying hello on this network, each one click from being a node.
            if (!sv.mesh_running) {
                put(sf, m, y, "The mesh service isn't running yet (it starts once the mesh has a name or a join code).",
                    kFaint);
                y += lh + gap;
            } else {
                put(sf, m, y,
                    sv.nearby.empty() ? std::string("No other PlayPlay boxes nearby right now.")
                                      : std::string("NEARBY BOXES"),
                    kFaint);
                y += lh + gap / 2;
                const std::uint32_t nw = std::max(140u, VW / 5);
                for (std::size_t i = 0; i < sv.nearby.size() && i < 4; ++i) {
                    const std::uint32_t nx = m + std::uint32_t(i) * (nw + m);
                    if (nx + nw > VW)
                        break;
                    const auto& near_box = sv.nearby[i];
                    button({nx, y, nw, bh}, "Add " + near_box.name + (near_box.on_mesh ? " (on a mesh)" : ""), Act::SetBtn,
                           20 + std::uint32_t(i), "add_nearby." + std::to_string(i));
                }
                if (!sv.nearby.empty())
                    y += bh + gap;
                for (std::size_t i = 0; i < sv.syncs.size() && i < 3; ++i) {
                    put(sf, m, y, clip_text(sf, "Sync " + sv.syncs[i], VW - 2 * m), kDim);
                    y += lh + 2;
                }
            }
        }
        y += m / 2;

        // Remote desktop: this screen in a browser on the station's network.
        heading("REMOTE DESKTOP");
        {
            const std::string fps_l = std::to_string(set_.remote_fps) + " frames a second";
            const std::uint32_t rw = wide("Remote desktop: Off") + m;
            const std::uint32_t setw = wide("Set password") + m, clrw = wide("Clear password") + m;
            const std::uint32_t fpsw = std::max(wide("30 frames a second"), wide(fps_l));
            const std::uint32_t fixed = rw + setw + clrw + fpsw + 2 * sb + 7 * m;
            const std::uint32_t pw = VW > fixed + 120 ? VW - fixed : 120;
            toggle(m, rw, "Remote desktop", set_.remote, 24, "remote");
            std::uint32_t x = 2 * m + rw;
            field({x, y, pw, bh}, SetRemotePass,
                  sv.remote_password ? "Password set" : "New password");
            x += pw + m;
            button({x, y, setw, bh}, "Set password", Act::SetBtn, 25, "set_remote_password", lit);
            x += setw + m;
            button({x, y, clrw, bh}, "Clear password", Act::SetBtn, 28, "clear_remote_password");
            x += clrw + m;
            put(uf, x, y + (bh - lh) / 2, clip_text(uf, fps_l, fpsw), kText);
            x += fpsw;
            button({x, y, sb, bh}, "-", Act::SetBtn, 26, "remote_fps_down");
            button({x + sb + m / 2, y, sb, bh}, "+", Act::SetBtn, 27, "remote_fps_up");
            y += bh + gap;
            std::string line;
            Colour tone = kFaint;
            if (cfg_.state_dir.empty()) {
                line = "Off here: there is no state folder to keep a password in.";
            } else if (!set_.remote) {
                line = "Off. Turn it on and set a password to use this screen from a browser on the station's network.";
            } else if (!sv.remote_password) {
                line = "Set a password to start it.";
                tone = kAccent;
            } else if (!remote_view.error.empty()) {
                line = "Not running: " + remote_view.error;
                tone = kAccent;
            } else if (remote_view.running) {
                line = "Open ";
                for (std::size_t i = 0; i < remote_view.addresses.size() && i < 3; ++i)
                    line += (i ? " or " : "") + remote_view.addresses[i];
                if (remote_view.addresses.empty())
                    line += "this box's address, port " + set_.remote_listen.substr(set_.remote_listen.rfind(':') + 1);
                line += " on a computer on this network. ";
                line += remote_view.viewers == 0   ? std::string("Nobody is watching.")
                        : remote_view.viewers == 1 ? std::string("1 browser is watching.")
                                                   : std::to_string(remote_view.viewers) + " browsers are watching.";
                tone = kText;
            } else {
                line = "Starting...";
            }
            put(sf, m, y, clip_text(sf, line, VW - 2 * m), tone);
            y += lh + m;
        }

        // Windows file sharing: the media folder as \\playplay\Media.
        if (sv.share_here) {
            heading("WINDOWS FILE SHARING");
            const std::uint32_t rw = wide("Share the media folder: Off") + m;
            const std::uint32_t setw = wide("Set password") + m;
            const std::uint32_t fixed = rw + setw + 4 * m;
            const std::uint32_t pw = VW > fixed + 120 ? VW - fixed : 120;
            toggle(m, rw, "Share the media folder", set_.share, 29, "share");
            std::uint32_t x = 2 * m + rw;
            field({x, y, pw, bh}, SetSharePass, "New sharing password");
            x += pw + m;
            button({x, y, setw, bh}, "Set password", Act::SetBtn, 30, "set_share_password", lit);
            y += bh + gap;
            std::string line;
            Colour tone = kFaint;
            const std::string& shs = sv.share_state;
            if (!set_.share)
                line = "Off. Turn it on and set a password to open this box's media from Windows computers.";
            else if (shs == "on")
                line = "On: \\\\playplay\\Media and \\\\playplay\\Aircheck, user studio. Only on this network.", tone = kText;
            else if (shs == "on-no-password")
                line = "Set a password to start sharing.", tone = kAccent;
            else if (shs.rfind("error", 0) == 0)
                line = "Not running: " + shs, tone = kAccent;
            else
                line = "Starting...";
            put(sf, m, y, clip_text(sf, line, VW - 2 * m), tone);
            y += lh + m;
        }

        // Speech and rendering: the resize filter renders use, the Whisper
        // model captions use, and downloading speech models.
        heading("SPEECH AND RENDERING");
        {
            const std::string sc_l = "Resize filter: " + set_.render_scaler;
            const std::string cap_file = [&] {
                const std::string wm = models_->whisper_model(set_.whisper_model);
                return wm.empty() ? std::string() : std::filesystem::path(wm).filename().string();
            }();
            const std::string cap_l = "Captions model: " +
                                      (cap_file.empty() ? std::string("none installed")
                                                        : set_.whisper_model.empty() ? "best installed (" + cap_file + ")"
                                                                                     : cap_file);
            const std::uint32_t scw = std::max(wide("Resize filter: bilinear"), wide(sc_l)) + m;
            button({m, y, scw, bh}, sc_l, Act::SetBtn, 31, "render_scaler");
            button({2 * m + scw, y, std::max(wide(cap_l) + m, VW / 4), bh}, cap_l, Act::SetBtn, 32, "whisper_model");
            y += bh + gap;
            {
                const std::string rr_l =
                    "Render frame rate: " + (set_.render_rate.empty() ? std::string("as it comes") : set_.render_rate);
                const std::string rt_l = "Rate change: " + (set_.render_retime == "motion"  ? std::string("motion (smooth, slow)")
                                                            : set_.render_retime == "blend" ? std::string("blend")
                                                                                            : std::string("repeat (quickest)"));
                const std::uint32_t rrw = std::max(wide("Render frame rate: as it comes"), wide(rr_l)) + m;
                button({m, y, rrw, bh}, rr_l, Act::SetBtn, 36, "render_rate");
                button({2 * m + rrw, y, std::max(wide("Rate change: motion (smooth, slow)") + m, wide(rt_l) + m), bh},
                       rt_l, Act::SetBtn, 37, "render_retime");
                y += bh + gap;
            }
            const auto& cat = models_->catalog();
            if (!cat.empty()) {
                const ModelInfo& mi = cat[model_pick_ % cat.size()];
                const auto ms = models_->status(mi.id);
                using S = ModelStore::Status::State;
                const std::string pick_l = "Model: " + mi.label;
                std::uint32_t pw2 = 0;
                for (const auto& c : cat)
                    pw2 = std::max(pw2, wide("Model: " + c.label));
                pw2 = std::min(pw2 + m, VW / 2);
                button({m, y, pw2, bh}, clip_text(uf, pick_l, pw2 - m), Act::SetBtn, 33, "model_pick");
                std::uint32_t x = 2 * m + pw2;
                const bool busy = ms.state == S::Downloading || ms.state == S::Checking || ms.state == S::Installing;
                const std::string act_l = busy ? "Cancel" : ms.state == S::Installed ? "Remove" : "Download";
                const std::uint32_t aw = wide("Download") + m;
                button({x, y, aw, bh}, act_l, Act::SetBtn, busy ? 35u : 34u, busy ? "model_cancel" : "model_get",
                       busy || ms.state == S::Installed ? std::nullopt : std::optional<Colour>(lit));
                x += aw + m;
                std::string line;
                Colour tone = kDim;
                char mb[32];
                std::snprintf(mb, sizeof mb, "%lld MB", static_cast<long long>(mi.bytes / 1000000));
                switch (ms.state) {
                case S::Installed: line = "On this box."; tone = kText; break;
                case S::Downloading: line = "Downloading, " + std::to_string(int(ms.progress * 100)) + "% of " + mb; break;
                case S::Checking: line = "Checking the download..."; break;
                case S::Installing: line = "Putting it in place..."; break;
                case S::Failed: line = "Failed: " + ms.note; tone = kAccent; break;
                case S::Missing: line = std::string("Not on this box (") + mb + " to download)."; tone = kFaint; break;
                }
                if (mi.kind == "kokoro" && ms.state == S::Installed)
                    line += " Spot Lab speaks with it.";
                put(sf, x, y + (bh - lh) / 2, clip_text(sf, line, VW > x + m ? VW - x - m : 0), tone);
                y += bh + m;
            }
        }

        heading("API AND PLAYPLAYCTL");
        const std::string api_l = "API token: " + sv.api_token;
        put(uf, m, y + (bh - lh) / 2, api_l, kText);
        button({m + std::max(2 * lw, wide(api_l) + m), y, bw + m, bh}, "New token", Act::SetBtn, 12, "new_api_token");
        y += bh + m;

        // Linked boxes: other PlayPlay boxes this one can use, and that can use it.
        heading("LINKED BOXES");
        if (link_book_) {
            const std::uint32_t tw = wide("Box links: Off") + m;
            const std::uint32_t lshoww = wide("Show pairing code") + m, llinkw = wide("Link") + m;
            const std::uint32_t fixed = tw + lshoww + llinkw + 5 * m;
            const std::uint32_t lfw = VW > fixed + 240 ? (VW - fixed) / 2 : 120;
            toggle(m, tw, "Box links", set_.link_server, 38, "link_server");
            std::uint32_t x = 2 * m + tw;
            button({x, y, lshoww, bh}, "Show pairing code", Act::SetBtn, 39, "link_show_code");
            x += lshoww + m;
            field({x, y, lfw, bh}, LinkAddress, "Other box's address");
            x += lfw + m;
            field({x, y, lfw, bh}, LinkCode, "Its pairing code");
            x += lfw + m;
            button({x, y, llinkw, bh}, "Link", Act::SetBtn, 40, "link_pair", lit);
            y += bh + gap;
            std::string line;
            Colour tone = kFaint;
            const std::string code = link_server_ ? link_server_->pairing_code() : std::string();
            const std::string port = set_.link_listen.substr(set_.link_listen.rfind(':') + 1);
            if (cfg_.state_dir.empty()) {
                line = "Off here: there is no state folder to keep links in.";
            } else if (!code.empty()) {
                line = "Pairing code " + code + " (" + box_name() + ", port " + port +
                       "). It works once, for two minutes.";
                tone = kAccent;
            } else if (!set_.link_server) {
                line = "Off. Other boxes can't link to this one. This box can still use boxes it is linked to.";
            } else if (!link_error_.empty()) {
                line = "Not running: " + link_error_;
                tone = kAccent;
            } else if (link_server_) {
                line = "Other boxes on this network can link to " + box_name() + " on port " + port +
                       " once you show them a pairing code.";
                tone = kText;
            } else {
                line = "Starting...";
            }
            put(sf, m, y, clip_text(sf, line, VW - 2 * m), tone);
            y += lh + gap;
            const auto peers = link_book_->peers();
            const auto targets = link_book_->targets();
            const std::uint32_t lvw = wide("Can: change what airs") + m, fgw = wide("Forget") + m;
            for (std::size_t i = 0; i < peers.size() && i < 6; ++i) {
                const LinkPeer& p = peers[i];
                const std::string can = p.level == LinkLevel::Watch ? "Can: watch"
                                        : p.level == LinkLevel::Run ? "Can: change off air"
                                                                    : "Can: change what airs";
                const std::uint32_t nw = VW > lvw + fgw + 4 * m ? VW - lvw - fgw - 4 * m : 80;
                put(uf, m, y + (bh - lh) / 2, clip_text(uf, p.name + " uses this box", nw), kText);
                button({2 * m + nw, y, lvw, bh}, can, Act::SetBtn, 1000 + 2 * std::uint32_t(i),
                       "link_level." + p.name,
                       p.level == LinkLevel::Air ? std::optional<Colour>(shade(kRed, 70)) : std::nullopt);
                button({3 * m + nw + lvw, y, fgw, bh}, "Forget", Act::SetBtn, 1001 + 2 * std::uint32_t(i),
                       "link_forget_peer." + p.name);
                y += bh + gap / 2;
            }
            for (std::size_t i = 0; i < targets.size() && i < 6; ++i) {
                const LinkTarget& t = targets[i];
                const std::uint32_t nw = VW > fgw + 3 * m ? VW - fgw - 3 * m : 80;
                put(uf, m, y + (bh - lh) / 2, clip_text(uf, "This box uses " + t.name + " at " + t.address, nw),
                    kText);
                button({2 * m + nw, y, fgw, bh}, "Forget", Act::SetBtn, 1200 + std::uint32_t(i),
                       "link_forget." + t.name);
                y += bh + gap / 2;
            }
            y += m / 2;
        }

        put(sf, m, y, clip_text(sf, sv.status, VW - 2 * m), kAccent);
        break;
    }

    case App::IO: {
        const Colour lit = app_colour(App::IO);
        const std::uint32_t lh = text ? sf.line_height() : 12;
        const std::uint32_t hh = text ? bf.line_height() : 14;
        const std::uint32_t gap = std::max(4u, m / 2);
        auto wide = [&](const std::string& t2) { return (text ? uf.measure(t2) : std::uint32_t(8 * t2.size())) + 2 * m; };
        std::uint32_t y = m;
        if (!io_) {
            put(bf, m, y, "The I/O hub isn't running", kText);
            put(sf, m, y + hh + gap, "Cameras, control surfaces and outputs start with the console.", kDim);
            break;
        }
        if (frame_ - iv_->read_frame > 30)
            refresh_io_view();
        const IoView& iv = *iv_;
        // Tabs.
        {
            std::uint32_t x = m;
            // Network sits beside Cameras; its tab number is the newest.
            const char* const tabs[] = {"Cameras", "Network", "Devices", "Controls", "Outputs", "Routing", "Sound"};
            const char* const keys[] = {"tab.cameras", "tab.network", "tab.devices", "tab.controls", "tab.outputs",
                                        "tab.routing", "tab.sound"};
            const std::uint32_t ids[] = {0, 4, 1, 2, 3, 5, 6};
            for (std::uint32_t i = 0; i < 7; ++i) {
                const std::uint32_t tw = std::max(wide(tabs[i]), VW / 10);
                button({x, y, tw, bh}, tabs[i], Act::IoBtn, ids[i], keys[i],
                       io_tab_ == ids[i] ? std::optional<Colour>(shade(lit, 60)) : std::nullopt);
                x += tw + gap;
            }
            const std::string again = "Look again";
            const std::uint32_t aw = wide(again);
            if (VW > x + aw + m)
                button({VW - aw - m, y, aw, bh}, again, Act::IoBtn, 40, "rescan");
            y += bh + m;
        }
        const std::uint32_t status_y = VH > lh + m ? VH - lh - m : y;
        auto row_text = [&](std::uint32_t x, std::uint32_t room, const std::string& t2, Colour c) {
            put(sf, x, y + (bh > lh ? (bh - lh) / 2 : 0), clip_text(sf, t2, room), c);
        };
        auto room_left = [&](std::uint32_t x, std::uint32_t right) { return right > x + m ? right - x - m : 0u; };

        if (io_tab_ == 0) {
            // Each camera source, what is on it and a button to pick another.
            const std::uint32_t pw = std::max(220u, VW / 3);
            for (std::size_t i = 0; i < iv.cameras.size() && y + bh < status_y; ++i) {
                const CameraInfo& c = iv.cameras[i];
                put(bf, m, y + (bh > hh ? (bh - hh) / 2 : 0), c.name, kText);
                const std::uint32_t nx = m + std::max(80u, VW / 10);
                std::string pick = c.want == "auto" ? "Any camera" : c.want == "none" ? "Nothing" : c.want;
                for (const auto& v2 : iv.devices.video)
                    if (v2.id == c.want)
                        pick = v2.name;
                const std::uint32_t px = VW > pw + m ? VW - pw - m : nx;
                row_text(nx, room_left(nx, px), c.device_name.empty() ? c.state : c.device_name + "  " + c.state,
                     c.state.rfind("live", 0) == 0 ? kGreen : kDim);
                button({px, y, pw, bh}, "Use: " + pick, Act::IoBtn, 10 + std::uint32_t(i), "camera." + std::to_string(i + 1));
                y += bh + gap;
            }
            // The PTZ pad, for a camera source whose camera has a head.
            std::size_t ptz_cam = iv.cameras.size();
            for (std::size_t i = 0; i < iv.ptz.size(); ++i)
                if (iv.ptz[i] && (ptz_cam == iv.cameras.size() || i == io_ptz_cam_))
                    ptz_cam = i;
            if (ptz_cam < iv.cameras.size() && y + bh < status_y) {
                y += gap;
                std::uint32_t x = m;
                const std::string who = "PTZ: " + iv.cameras[ptz_cam].name;
                const std::uint32_t ww = std::max(wide(who), VW / 10);
                button({x, y, ww, bh}, who, Act::IoBtn, 1000, "ptz.camera", shade(lit, 60));
                x += ww + gap;
                struct Pad {
                    const char* label;
                    std::uint32_t code;
                    const char* key;
                };
                static const Pad pad[] = {{"Left", 1001, "ptz.left"},  {"Right", 1002, "ptz.right"},
                                          {"Up", 1003, "ptz.up"},      {"Down", 1004, "ptz.down"},
                                          {"Zoom in", 1005, "ptz.in"}, {"Zoom out", 1006, "ptz.out"},
                                          {"Home", 1007, "ptz.home"}};
                for (const Pad& p2 : pad) {
                    const std::uint32_t bw2 = wide(p2.label);
                    if (x + bw2 + m > VW)
                        break;
                    button({x, y, bw2, bh}, p2.label, Act::IoBtn, p2.code, p2.key);
                    x += bw2 + gap;
                }
                y += bh + gap;
                x = m;
                const std::string sv = io_ptz_save_ ? "Saving..." : "Save";
                const std::uint32_t sw2 = std::max(wide(sv), wide("Saving..."));
                button({x, y, sw2, bh}, sv, Act::IoBtn, 1008, "ptz.save",
                       io_ptz_save_ ? std::optional<Colour>(shade(kAccent, 70)) : std::nullopt);
                x += sw2 + gap;
                for (std::uint32_t pn = 1; pn <= 6; ++pn) {
                    const std::string l2 = std::to_string(pn);
                    const std::uint32_t bw2 = std::max(wide(l2), bh);
                    if (x + bw2 + m > VW)
                        break;
                    button({x, y, bw2, bh}, l2, Act::IoBtn, 1010 + pn, "ptz.preset." + l2);
                    x += bw2 + gap;
                }
                row_text(x, room_left(x, VW), io_ptz_save_ ? "Press a number to save this position" : "Presets",
                         kFaint);
                y += bh + gap;
            }
            y += m;
            put(bf, m, y, "CAMERAS AND CAPTURE CARDS FOUND", kText);
            y += hh + gap;
            if (iv.devices.video.empty()) {
                put(sf, m, y, "None. Plug one in and it shows up here, and on a free camera source.", kFaint);
                y += lh + gap;
            }
            for (const auto& v2 : iv.devices.video) {
                if (y + lh >= status_y)
                    break;
                std::string fm;
                for (const auto& f2 : v2.formats)
                    fm += (fm.empty() ? "" : " ") + f2;
                put(sf, m, y, clip_text(sf, v2.name + "  (" + v2.id + ")  " + fm, VW - 2 * m), kDim);
                y += lh + gap;
            }
            y += m;
            if (y + hh < status_y) {
                put(bf, m, y, "SOUND", kText);
                y += hh + gap;
            }
            if (iv.devices.audio.empty() && y + lh < status_y)
                put(sf, m, y, "No sound devices found.", kFaint);
            for (const auto& a2 : iv.devices.audio) {
                if (y + lh >= status_y)
                    break;
                const std::string io2 = a2.capture && a2.playback ? "in and out" : a2.capture ? "in" : "out";
                put(sf, m, y, clip_text(sf, a2.name + "  " + a2.id + "  " + io2, VW - 2 * m), kDim);
                y += lh + gap;
            }
        } else if (io_tab_ == 1) {
            // Keyboards, mice, jog wheels, MIDI and the rest. A claimed
            // device only drives bindings; it stops typing and pointing.
            put(sf, m, y, clip_text(sf, "Claim a device to keep it for bindings only: it stops typing and pointing.",
                                    VW - 2 * m), kFaint);
            y += lh + gap;
            const std::uint32_t cw = std::max(wide("Release"), VW / 9);
            for (std::size_t i = 0; i < iv.devices.inputs.size() && y + bh < status_y; ++i) {
                const InputDevice& d = iv.devices.inputs[i];
                const bool on = iv.claimed(d.id);
                const std::uint32_t kx = m + std::max(110u, VW / 8);
                put(uf, m, y + (bh > lh ? (bh - lh) / 2 : 0), to_string(d.kind), on ? lit : kText);
                const std::uint32_t bx = VW > cw + m ? VW - cw - m : kx;
                row_text(kx, room_left(kx, bx), d.name + "  (" + d.id + ")", kDim);
                button({bx, y, cw, bh}, on ? "Release" : "Claim", Act::IoBtn, 100 + std::uint32_t(i), "claim." + d.id,
                       on ? std::optional<Colour>(shade(kGreen, 70)) : std::nullopt);
                y += bh + gap;
            }
            if (iv.devices.inputs.empty())
                put(sf, m, y, "No input devices found.", kFaint);
        } else if (io_tab_ == 2) {
            // Learn a button, give it an action, and the list.
            const std::string learn_l = iv.learning ? "Press something..." : "Learn a button";
            const std::uint32_t lw2 = std::max(wide(learn_l), wide("Press something..."));
            button({m, y, lw2, bh}, learn_l, Act::IoBtn, 200, "learn",
                   iv.learning ? std::optional<Colour>(shade(lit, 60)) : std::nullopt);
            const std::uint32_t tx = 2 * m + lw2;
            row_text(tx, room_left(tx, VW), iv.learned.empty() ? std::string("Then press the button, key, pad or knob.")
                                                                 : "Caught: " + iv.learned,
                     iv.learned.empty() ? kFaint : kText);
            y += bh + gap;
            const std::uint32_t bw = std::max(wide("Bind"), VW / 10);
            const std::uint32_t aw = VW > bw + 4 * m ? (VW - bw - 4 * m) / 2 : VW / 3;
            field({m, y, aw, bh}, IoAction, "Action, e.g. switcher.cut");
            field({2 * m + aw, y, aw, bh}, IoArgs, "Arguments, e.g. {\"source\": 2}");
            button({3 * m + 2 * aw, y, bw, bh}, "Bind", Act::IoBtn, 201, "bind", lit);
            y += bh + gap;
            put(sf, m, y, clip_text(sf, "A fader or knob: put \"$value\" where its position goes.", VW - 2 * m), kFaint);
            y += lh + m;
            const std::uint32_t rw = std::max(wide("Remove"), VW / 10);
            for (std::size_t i = 0; i < iv.bindings.size() && y + bh < status_y; ++i) {
                const Binding& b = iv.bindings[i];
                const std::uint32_t bx = VW > rw + m ? VW - rw - m : m;
                std::string line = b.label.empty() ? b.action : b.label;
                line += "  <-  " + b.trigger;
                if (b.args != "{}")
                    line += "  " + b.args;
                row_text(m, room_left(m, bx), line, kText);
                button({bx, y, rw, bh}, "Remove", Act::IoBtn, 300 + std::uint32_t(i), "unbind." + std::to_string(i));
                y += bh + gap;
            }
            if (iv.bindings.empty())
                put(sf, m, y, "No bindings yet.", kFaint);
        } else if (io_tab_ == 4) {
            // Network cameras: what the search found, and the ones added.
            const std::string srch = iv.searching ? "Searching..." : "Search";
            const std::uint32_t sw2 = std::max(wide(srch), wide("Searching..."));
            button({m, y, sw2, bh}, srch, Act::IoBtn, 1100, "search",
                   iv.searching ? std::optional<Colour>(shade(lit, 60)) : std::nullopt);
            const std::uint32_t tx = 2 * m + sw2;
            row_text(tx, room_left(tx, VW),
                     have_ffmpeg() ? std::string("ONVIF cameras, NDI sources and RTSP cameras that announce themselves")
                                   : std::string("ffmpeg isn't installed, so network streams can't be shown"),
                     have_ffmpeg() ? kFaint : kAccent);
            y += bh + gap;
            const std::uint32_t fw = std::max(wide("Fill in"), VW / 12);
            std::size_t shown = 0;
            for (std::size_t i = 0; i < iv.found.size() && shown < 6 && y + bh < status_y; ++i, ++shown) {
                const NetSource& x2 = iv.found[i];
                const std::uint32_t bx = VW > fw + m ? VW - fw - m : m;
                std::string line = std::string(to_string(x2.kind)) + "  " + (x2.name.empty() ? x2.address : x2.name);
                if (!x2.model.empty())
                    line += "  " + x2.model;
                if (!x2.address.empty())
                    line += "  " + x2.address;
                if (x2.ptz)
                    line += "  PTZ";
                row_text(m, room_left(m, bx), line, kText);
                button({bx, y, fw, bh}, "Fill in", Act::IoBtn, 1200 + std::uint32_t(i), "fill." + x2.id);
                y += bh + gap;
            }
            if (iv.found.empty() && y + lh < status_y) {
                put(sf, m, y, iv.searching ? "Looking..." : "Nothing found yet. Cameras can also be added by address.",
                    kFaint);
                y += lh + gap;
            }
            y += gap;
            // The new camera's boxes: three rows.
            if (y + 3 * (bh + gap) < status_y) {
                const std::uint32_t half = VW > 3 * m ? (VW - 3 * m) / 2 : VW / 2;
                field({m, y, half / 2, bh}, NetName, "Camera name");
                field({m + half / 2 + m, y, VW > half / 2 + 3 * m ? VW - half / 2 - 3 * m : half, bh}, NetUrl,
                      "Stream: rtsp://, srt://, http://, udp://");
                y += bh + gap;
                const std::uint32_t third = VW > 4 * m ? (VW - 4 * m) / 3 : VW / 3;
                field({m, y, third, bh}, NetOnvif, "ONVIF: http://.../onvif/device_service");
                field({2 * m + third, y, third, bh}, NetUser, "User name");
                field({3 * m + 2 * third, y, third, bh}, NetPass, "Password");
                y += bh + gap;
                const std::string kind = "PTZ: " + ptz_kinds()[io_ptz_kind_ % ptz_kinds().size()];
                const std::uint32_t kw = std::max(wide("PTZ: visca-tcp"), VW / 9);
                const std::uint32_t aw2 = std::max(wide("Add"), VW / 12);
                button({m, y, kw, bh}, kind, Act::IoBtn, 1101, "ptz_kind");
                const std::uint32_t hx = 2 * m + kw;
                const std::uint32_t hw = VW > hx + aw2 + 2 * m ? VW - hx - aw2 - 2 * m : VW / 4;
                field({hx, y, hw, bh}, NetPtzHost, "VISCA address[:port] (the stream's host if empty)");
                button({hx + hw + m, y, aw2, bh}, "Add", Act::IoBtn, 1102, "add_camera", lit);
                y += bh + m;
            }
            const std::uint32_t rw = std::max(wide("Remove"), VW / 12);
            for (std::size_t i = 0; i < iv.netcams.size() && y + bh < status_y; ++i) {
                const NetCam& c = iv.netcams[i];
                const std::uint32_t bx = VW > rw + m ? VW - rw - m : m;
                std::string line = c.name + "  " + (c.url.empty() ? c.onvif : c.url);
                if (c.ptz != "none")
                    line += "  PTZ " + c.ptz;
                if (!c.user.empty())
                    line += "  as " + c.user;
                line += "  " + c.state;
                row_text(m, room_left(m, bx), line, c.state.rfind("failed", 0) == 0 ? kAccent : kDim);
                button({bx, y, rw, bh}, "Remove", Act::IoBtn, 1300 + std::uint32_t(i), "remove_camera." + c.id);
                y += bh + gap;
            }
        } else if (io_tab_ == 3) {
            // Where program goes: UDP streams and recordings.
            if (!IoHub::encoder()) {
                put(sf, m, y, "This build has no MPEG-2 encoder, so outputs can't send.", kAccent);
                y += lh + gap;
            }
            const std::string kind = output_kinds()[io_kind_ % output_kinds().size()];
            const std::uint32_t kw = std::max(wide("Kind: rtmp"), VW / 10);
            const std::uint32_t aw2 = std::max(wide("Add"), VW / 12);
            const std::uint32_t nw = std::max(100u, VW / 7);
            const std::uint32_t rw2 = std::max(80u, VW / 10);
            const std::uint32_t tw2 = VW > kw + aw2 + nw + rw2 + 6 * m ? VW - kw - aw2 - nw - rw2 - 6 * m : VW / 4;
            std::uint32_t x = m;
            button({x, y, kw, bh}, "Kind: " + kind, Act::IoBtn, 401, "kind");
            x += kw + m;
            field({x, y, nw, bh}, IoOutName, "Name");
            x += nw + m;
            field({x, y, tw2, bh}, IoOutTarget,
                  kind == "file"      ? "File name"
                  : kind == "ndi"     ? "NDI name (empty: PlayPlay and the output's name)"
                  : kind == "display" ? "Screen, e.g. HDMI-A-2 (empty: the first spare one)"
                  : kind == "virtual" ? "Camera, e.g. PlayPlay Out 1 (empty: the first free one)"
                                      : "Host:port");
            x += tw2 + m;
            field({x, y, rw2, bh}, IoOutRate, "kb/s (6000)");
            x += rw2 + m;
            button({x, y, aw2, bh}, "Add", Act::IoBtn, 400, "add_output", lit);
            y += bh + m;
            if (kind == "display") {
                std::string have;
                for (const auto& scr : iv.screens)
                    have += (have.empty() ? "" : ", ") + scr;
                put(sf, m, y, have.empty() ? "No spare screen is plugged in. Plug one into this computer to use it as an output."
                                           : "Spare screens: " + have,
                    have.empty() ? kAccent : kDim);
                y += lh + gap;
            } else if (kind == "virtual") {
                std::string have;
                for (const auto& c : iv.cams)
                    have += (have.empty() ? "" : ", ") + c;
                put(sf, m, y,
                    have.empty() ? "No free virtual camera. Each one shows up in other programs as a webcam."
                                 : "Free virtual cameras (other programs see them as webcams): " + have,
                    have.empty() ? kAccent : kDim);
                y += lh + gap;
            }
            const std::uint32_t ow = std::max(wide("Remove"), VW / 12);
            const std::uint32_t fw2 = std::max(wide("From: Preview"), VW / 7);
            for (std::size_t i = 0; i < iv.outputs.size() && y + bh < status_y; ++i) {
                const OutputInfo& o = iv.outputs[i];
                const std::uint32_t rx = VW > 2 * ow + 2 * m ? VW - ow - m : m;
                const std::uint32_t ox0 = rx > ow + m ? rx - ow - m : m;
                const std::uint32_t fx = ox0 > fw2 + m ? ox0 - fw2 - m : m;
                button({fx, y, fw2, bh}, "From: " + route_label(o.cfg.source), Act::IoBtn, 502 + std::uint32_t(i) * 4,
                       "from." + o.cfg.name, o.cfg.source == "program" ? std::nullopt : std::optional<Colour>(shade(lit, 55)));
                const std::uint32_t ox = ox0;
                char mb[32];
                std::snprintf(mb, sizeof mb, "%.1f MB", double(o.bytes) / 1e6);
                const bool encoded = o.cfg.kind != "ndi" && o.cfg.kind != "display" && o.cfg.kind != "virtual";
                std::uint32_t text_end = fx;
                if (!encoded) {
                    // Picture outputs can be stretched and retimed; the button steps through presets.
                    const std::string sl =
                        "Shape: " + shape_label(o.cfg.size, o.cfg.stretch, o.cfg.rate, o.cfg.retime);
                    const std::uint32_t shw = std::max(wide(sl), VW / 7);
                    const std::uint32_t sx = fx > shw + m ? fx - shw - m : m;
                    const bool plain = o.cfg.size.empty() && o.cfg.rate.empty();
                    button({sx, y, shw, bh}, sl, Act::IoBtn, 503 + std::uint32_t(i) * 4, "shape." + o.cfg.name,
                           plain ? std::nullopt : std::optional<Colour>(shade(lit, 55)));
                    text_end = sx;
                }
                const std::string target = !o.cfg.target.empty()        ? o.cfg.target
                                           : o.cfg.kind == "display" ? "first spare screen"
                                           : o.cfg.kind == "virtual" ? "first free camera"
                                                                     : o.cfg.target;
                const std::string line = o.cfg.name + "  " + o.cfg.kind + " " + target + "  " +
                                         (encoded ? std::to_string(o.cfg.kbps) + " kb/s  " : std::string()) + o.state +
                                         (o.bytes && encoded ? std::string("  ") + mb : "");
                row_text(m, room_left(m, text_end), line, o.cfg.on ? kText : kDim);
                button({ox, y, ow, bh}, o.cfg.on ? "On" : "Off", Act::IoBtn, 500 + std::uint32_t(i) * 4,
                       "output." + o.cfg.name, o.cfg.on ? std::optional<Colour>(shade(kGreen, 70)) : std::nullopt);
                button({rx, y, ow, bh}, "Remove", Act::IoBtn, 501 + std::uint32_t(i) * 4, "remove." + o.cfg.name);
                y += bh + gap;
            }
            if (iv.outputs.empty())
                put(sf, m, y, "No outputs yet. Add a UDP stream (multicast works) or a recording.", kFaint);
        } else if (io_tab_ == 5) {
            // Routing: a row per output, a column per source; the lit cell is what it carries.
            const auto srcs = route_sources();
            if (iv.outputs.empty()) {
                put(sf, m, y, "No outputs yet. Add a stream, recording or NDI output on the Outputs tab, then route it here.",
                    kFaint);
            } else {
                const std::uint32_t name_w = std::max(120u, VW / 6);
                const std::uint32_t cols = std::uint32_t(std::min<std::size_t>(srcs.size(), 66));
                const std::uint32_t avail = VW > name_w + 3 * m ? VW - name_w - 3 * m : 0;
                const std::uint32_t cw = cols ? std::max(24u, avail / cols) : 0;
                const std::uint32_t shown = cw ? std::min(cols, std::max(1u, avail / cw)) : 0;
                // Source names across the top.
                for (std::uint32_t c = 0; c < shown; ++c)
                    put(sf, name_w + 2 * m + c * cw + 2, y, clip_text(sf, srcs[c].second, cw > 6 ? cw - 6 : cw),
                        c < 2 ? kText : kDim);
                y += lh + gap;
                for (std::size_t r = 0; r < iv.outputs.size() && r < 16 && y + bh < status_y; ++r) {
                    const OutputConfig& oc = iv.outputs[r].cfg;
                    row_text(m, name_w, oc.name + "  " + oc.kind, oc.on ? kText : kDim);
                    for (std::uint32_t c = 0; c < shown; ++c) {
                        const bool on = srcs[c].first == oc.source;
                        button({name_w + 2 * m + c * cw, y, cw > 4 ? cw - 4 : cw, bh}, on ? "X" : "",
                               Act::IoBtn, 2000 + std::uint32_t(r) * 66 + c,
                               "route." + oc.name + "." + srcs[c].first,
                               on ? std::optional<Colour>(shade(oc.on ? kGreen : lit, 70)) : std::nullopt);
                    }
                    y += bh + gap;
                }
                if (shown < cols && y + lh < status_y) {
                    put(sf, m, y, clip_text(sf, std::to_string(cols - shown) +
                                                    " more inputs don't fit here; io.route reaches every one.",
                                            VW - 2 * m),
                        kFaint);
                    y += lh + gap;
                }
                if (y + lh < status_y)
                    put(sf, m, y, clip_text(sf, "Camera inputs pick their device on the Cameras tab. A running output "
                                                "restarts on its new source.", VW - 2 * m),
                        kFaint);
            }
        } else if (io_tab_ == 6) {
            // Sound: which card carries program and monitor sound, and the
            // microphones and line inputs with what each follows.
            if (!audio_) {
                put(sf, m, y, "Sound isn't running on this console.", kFaint);
            } else {
                const AudioStatus& as = iv.audio;
                auto meter = [&](std::uint32_t x, std::uint32_t w2, float peak) {
                    const std::uint32_t mh = std::max(4u, bh / 3), my = y + (bh - mh) / 2;
                    gfx::fill_rect_bgra(v, {x, my, w2, mh}, Colour{50, 54, 66, 255});
                    const std::uint32_t lit_w = std::uint32_t(float(w2) * std::clamp(peak, 0.0f, 1.0f));
                    if (lit_w)
                        gfx::fill_rect_bgra(v, {x, my, lit_w, mh}, peak > 0.89f ? kRed : peak > 0.5f ? kAccent : kGreen);
                };
                const std::uint32_t name_w = std::max(160u, VW / 4);
                const std::uint32_t meter_w = std::max(60u, VW / 10);
                row_text(m, name_w, "Program sound: " + (as.program_out == "off" ? std::string("nothing") : as.program_out),
                         as.state.rfind("failed", 0) == 0 ? kRed : kText);
                row_text(m + name_w, room_left(m + name_w, VW - meter_w - 2 * m),
                         "Monitor: " + (as.monitor_out == "off" ? std::string("nothing") : as.monitor_out) + "   " + as.state,
                         kDim);
                meter(VW - meter_w - m, meter_w, as.peak);
                y += bh + gap;
                put(sf, m, y, "SOUND CARDS", kDim);
                y += lh + gap;
                const std::uint32_t bw2 = std::max(wide("Monitor"), VW / 12);
                std::size_t shown_cards = 0;
                for (std::size_t i = 0; i < iv.sound.size() && i < 90 && y + bh < status_y; ++i) {
                    const SoundDevice& d = iv.sound[i];
                    if (!d.playback)
                        continue;
                    ++shown_cards;
                    const std::uint32_t bx = VW > 2 * (bw2 + gap) + m ? VW - 2 * (bw2 + gap) - m : m;
                    row_text(m, room_left(m, bx), d.device + "  " + d.label, kText);
                    const bool pg = as.program_out == d.device, mo = as.monitor_out == d.device;
                    button({bx, y, bw2, bh}, "Program", Act::IoBtn, 4000 + std::uint32_t(i), "sound.program." + d.device,
                           pg ? std::optional<Colour>(shade(kGreen, 70)) : std::nullopt);
                    button({bx + bw2 + gap, y, bw2, bh}, "Monitor", Act::IoBtn, 4100 + std::uint32_t(i),
                           "sound.monitor." + d.device, mo ? std::optional<Colour>(shade(lit, 60)) : std::nullopt);
                    y += bh + gap;
                }
                if (y + bh < status_y) {
                    std::uint32_t x = m;
                    for (const auto& [label, id, key] :
                         {std::tuple<std::string, std::uint32_t, std::string>{"Program: default", 4098, "sound.program.default"},
                          {"Program off", 4099, "sound.program.off"},
                          {"Monitor off", 4199, "sound.monitor.off"}}) {
                        const std::uint32_t w2 = wide(label);
                        if (x + w2 + m > VW)
                            break;
                        button({x, y, w2, bh}, label, Act::IoBtn, id, key);
                        x += w2 + gap;
                    }
                    if (!shown_cards)
                        row_text(x, room_left(x, VW), "No sound card found on this box.", kFaint);
                    y += bh + gap;
                }
                if (iv.virtual_sound && y + bh < status_y) {
                    // The loopback card: program sound out to other programs, theirs in.
                    const bool vm = !as.virtual_out.empty() && as.virtual_out != "off";
                    bool app_in = false;
                    for (const auto& in : as.inputs)
                        app_in = app_in || in.cfg.device == kAppSoundIn;
                    const std::string l1 = vm ? "Apps hear program: on" : "Apps hear program: off";
                    const std::string l2 = "Add sound from apps";
                    const std::uint32_t w1 = wide(l1), w2b = wide(l2);
                    std::uint32_t x = m;
                    button({x, y, w1, bh}, l1, Act::IoBtn, 4700, "sound.virtual_mic",
                           vm ? std::optional<Colour>(shade(kGreen, 70)) : std::nullopt);
                    x += w1 + gap;
                    if (!app_in && x + w2b + m < VW) {
                        button({x, y, w2b, bh}, l2, Act::IoBtn, 4701, "sound.app_sound");
                        x += w2b + gap;
                    }
                    row_text(x, room_left(x, VW), "Programs record hw:PlayPlay,1,0 and play into hw:PlayPlay,0,1",
                             kFaint);
                    y += bh + gap;
                }
                if (y + lh < status_y) {
                    put(sf, m, y, "MICROPHONES AND LINE INPUTS", kDim);
                    y += lh + gap;
                }
                const std::uint32_t sw2 = std::max(wide("+"), bh);
                const std::uint32_t fw2 = std::max(wide("Heard: always"), VW / 5);
                const std::uint32_t rw2 = wide("Remove");
                for (std::size_t k = 0; k < as.inputs.size() && k < 16 && y + bh < status_y; ++k) {
                    const AudioInInfo& in = as.inputs[k];
                    const std::string follow = in.cfg.follow == "always" ? std::string("Heard: always")
                                               : in.cfg.follow == "off"  ? std::string("Muted")
                                                                         : "With " + route_label(in.cfg.follow);
                    const std::uint32_t right_w = fw2 + 2 * sw2 + meter_w + rw2 + 6 * gap + wide("-60 dB");
                    const std::uint32_t bx = VW > right_w + m ? VW - right_w - m : m;
                    row_text(m, room_left(m, bx), in.cfg.device + "  " + in.state,
                             in.state.rfind("failed", 0) == 0 ? kRed : in.heard ? kGreen : kDim);
                    std::uint32_t x = bx;
                    button({x, y, fw2, bh}, follow, Act::IoBtn, 4300 + std::uint32_t(k), "sound.follow." + in.cfg.device,
                           in.heard ? std::optional<Colour>(shade(kGreen, 60)) : std::nullopt);
                    x += fw2 + gap;
                    button({x, y, sw2, bh}, "-", Act::IoBtn, 4400 + std::uint32_t(k), "sound.quieter." + in.cfg.device);
                    x += sw2 + gap;
                    const std::string db = std::to_string(in.cfg.gain_db) + " dB";
                    row_text(x, wide("-60 dB"), db, kText);
                    x += wide("-60 dB") + gap;
                    button({x, y, sw2, bh}, "+", Act::IoBtn, 4500 + std::uint32_t(k), "sound.louder." + in.cfg.device);
                    x += sw2 + gap;
                    meter(x, meter_w, in.peak);
                    x += meter_w + gap;
                    button({x, y, rw2, bh}, "Remove", Act::IoBtn, 4600 + std::uint32_t(k), "sound.remove." + in.cfg.device);
                    y += bh + gap;
                }
                for (std::size_t i = 0; i < iv.sound.size() && i < 90 && y + bh < status_y; ++i) {
                    const SoundDevice& d = iv.sound[i];
                    bool added = false;
                    for (const auto& in : as.inputs)
                        added = added || in.cfg.device == d.device;
                    if (!d.capture || added)
                        continue;
                    const std::uint32_t aw = wide("Add");
                    const std::uint32_t bx = VW > aw + m ? VW - aw - m : m;
                    row_text(m, room_left(m, bx), d.device + "  " + d.label, kDim);
                    button({bx, y, aw, bh}, "Add", Act::IoBtn, 4200 + std::uint32_t(i), "sound.add." + d.device);
                    y += bh + gap;
                }
                if (y + lh < status_y)
                    put(sf, m, y, clip_text(sf, "An input set to follow a camera is heard only while that camera is on "
                                                "program. The playout's sound goes to the program card.", VW - 2 * m),
                        kFaint);
            }
        }
        put(sf, m, status_y, clip_text(sf, io_status_, VW - 2 * m), kAccent);
        break;
    }

    case App::CG: {
        auto& E = *cg_;
        const Colour lit = app_colour(App::CG);
        const std::uint32_t lh = text ? sf.line_height() : 12;
        const std::uint32_t gap = std::max(4u, m / 2);
        auto wide = [&](const std::string& t2) { return (text ? uf.measure(t2) : std::uint32_t(8 * t2.size())) + 2 * m; };
        const auto kinds = cg::presets();
        // A row of buttons that wraps; returns the x after the last one.
        std::uint32_t x = m, y = m;
        auto btn = [&](const std::string& label, std::uint32_t what, const std::string& key,
                       std::optional<Colour> c = std::nullopt, std::uint32_t right = 0) {
            const std::uint32_t bw2 = wide(label);
            const std::uint32_t edge = right ? right : VW;
            if (x + bw2 + m > edge)
                return;
            button({x, y, bw2, bh}, label, Act::CgBtn, what, key, c);
            x += bw2 + gap;
        };
        auto label_at = [&](const std::string& t2, Colour c = kDim) {
            put(sf, x, y + (bh > lh ? (bh - lh) / 2 : 0), t2, c);
            x += (text ? sf.measure(t2) : std::uint32_t(7 * t2.size())) + gap;
        };
        // Making: a kind, a brief, New and Generate.
        btn("Kind: " + kinds[E.kind % kinds.size()], 2, "kind", shade(lit, 55));
        btn("New", 1, "new");
        {
            const std::uint32_t fw = std::max(120u, VW / 7);
            if (x + 2 * (fw + gap) + m < VW) {
                field({x, y, fw, bh}, CgTitle, "Title for Generate");
                x += fw + gap;
                field({x, y, fw, bh}, CgSubtitle, "Second line");
                x += fw + gap;
            }
        }
        btn(std::string("Pace: ") + detail::kCgStyles[E.style % 3], 4, "style");
        btn(std::string("Colour: ") + detail::cg_accents()[E.accent % detail::cg_accents().size()].name, 5, "accent");
        btn("Generate", 3, "generate", shade(lit, 75));
        y += bh + gap;
        x = m;
        // Keeping and airing it.
        {
            const std::uint32_t fw = std::max(140u, VW / 6);
            field({x, y, fw, bh}, CgName, "Graphic name");
            x += fw + gap;
        }
        btn(E.unsaved ? "Save*" : "Save", 6, "save");
        btn("Duplicate", 7, "duplicate");
        btn("To trash", 8, "trash");
        x += m;
        btn("Send to CG", 10, "send");
        btn("Take in", 11, "take_in", Colour{20, 120, 52, 255});
        btn("Take out", 12, "take_out", Colour{160, 24, 32, 255});
        {
            const std::string on = st.cg_name.empty() ? std::string("CG channel: empty")
                                                      : "CG: " + st.cg_name + " (" + st.cg_phase + ")";
            const bool live = st.cg_phase == "on" || st.cg_phase == "in" || st.cg_phase == "out";
            if (x + m < VW)
                put(sf, x, y + (bh > lh ? (bh - lh) / 2 : 0), clip_text(sf, on, VW - x - m), live ? kRed : kDim);
        }
        y += bh + m;

        const std::uint32_t status_y = VH > lh + m ? VH - lh - m : y;
        const std::uint32_t body_top = y;
        const std::uint32_t lw = std::max(150u, VW / 7);
        const std::uint32_t rw = std::max(320u, VW * 3 / 10);
        const std::uint32_t cx = m + lw + m;
        const std::uint32_t cw = VW > lw + rw + 4 * m ? VW - lw - rw - 4 * m : 0;
        const std::uint32_t rx = cx + cw + m;

        // The library.
        put(bf, m, y, "LIBRARY", kText);
        y += (text ? bf.line_height() : 14) + gap;
        const auto& names = E.names();
        if (names.empty()) {
            for (const auto& l2 : wrap(sf, "Nothing saved yet. Save a graphic and it shows here.", lw))
                if (y + lh < status_y) {
                    put(sf, m, y, l2, kFaint);
                    y += lh;
                }
        }
        if (E.top >= names.size())
            E.top = names.size() > 5 ? names.size() - 5 : 0;
        for (std::size_t i = E.top; i < names.size() && y + 2 * bh + gap < status_y; ++i) {
            const bool open = names[i] == E.file;
            button({m, y, lw, bh}, clip_text(uf, names[i], lw - 2 * m), Act::CgBtn, 100 + std::uint32_t(i),
                   "lib." + lower(names[i]), open ? std::optional<Colour>(shade(lit, 55)) : std::nullopt);
            y += bh + gap;
        }
        if (names.size() > 5 && y + bh < status_y) {
            const std::uint32_t hw = (lw - gap) / 2;
            button({m, y, hw, bh}, "Up", Act::CgBtn, 370, "lib.up");
            button({m + hw + gap, y, hw, bh}, "Down", Act::CgBtn, 371, "lib.down");
        }

        // The preview, animated, with the picked element outlined.
        y = body_top;
        std::uint32_t pvw = cw, pvh = cw * 9 / 16;
        const std::uint32_t room_h = status_y > body_top + 6 * bh ? status_y - body_top - 4 * bh - 2 * m : 0;
        if (pvh > room_h) {
            pvh = room_h;
            pvw = pvh * 16 / 9;
        }
        if (pvw > 16 && pvh > 16) {
            // A checker shows what is see-through.
            const std::uint32_t sq = std::max(8u, pvh / 18);
            for (std::uint32_t yy = 0; yy < pvh; yy += sq)
                for (std::uint32_t xx = 0; xx < pvw; xx += sq)
                    gfx::fill_rect_bgra(v, {cx + xx, y + yy, std::min(sq, pvw - xx), std::min(sq, pvh - yy)},
                                        ((xx / sq + yy / sq) % 2) ? Colour{48, 52, 62, 255} : Colour{36, 40, 48, 255});
            double t = 0, clock = 0;
            const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now().time_since_epoch())
                                 .count();
            const cg::Phase ph = E.preview_at(now, t, clock);
            gfx::Image pic(pvw, pvh);
            E.preview.draw(E.g, {}, ph, t, clock, pic);
            gfx::draw_image(v, pic, std::int32_t(cx), std::int32_t(y));
            if (E.sel < E.g.elements.size() && E.g.width > 0 && E.g.height > 0) {
                const auto& el = E.g.elements[E.sel];
                const double sx = double(pvw) / E.g.width, sy = double(pvh) / E.g.height;
                const auto ex = std::int64_t(el.x * sx), ey = std::int64_t(el.y * sy);
                const auto ew = std::int64_t(el.w * sx), eh = std::int64_t(el.h * sy);
                const std::int64_t x0 = std::clamp<std::int64_t>(ex, 0, pvw - 1),
                                   y0 = std::clamp<std::int64_t>(ey, 0, pvh - 1);
                const std::int64_t x1 = std::clamp<std::int64_t>(ex + ew, x0 + 1, pvw),
                                   y1 = std::clamp<std::int64_t>(ey + eh, y0 + 1, pvh);
                frame_rect(v, {cx + std::uint32_t(x0), y + std::uint32_t(y0), std::uint32_t(x1 - x0), std::uint32_t(y1 - y0)},
                           1, kAccent);
            }
            frame_rect(v, {cx, y, pvw, pvh}, 1, kBorderOff);
            static const char* const kPh[] = {"off", "in", "on", "out"};
            put(sf, cx + gap, y + pvh + gap / 2,
                std::string("Preview: ") + (E.preview_loop ? kPh[int(ph)] : "holding on") + "   " +
                    std::to_string(cg::in_ms(E.g)) + " ms in, " + std::to_string(cg::out_ms(E.g)) + " ms out",
                kDim);
            y += pvh + lh + gap;
        }
        x = cx;
        btn(E.preview_loop ? "Hold on" : "Play in and out", 9, "preview", std::nullopt, cx + cw);
        btn("+ Box", 383, "add_box", std::nullopt, cx + cw);
        btn("+ Text", 384, "add_text", std::nullopt, cx + cw);
        y += bh + gap;
        // The elements, bottom layer first.
        x = cx;
        for (std::size_t i = 0; i < E.g.elements.size(); ++i) {
            const auto& el = E.g.elements[i];
            const std::string l2 = std::to_string(i + 1) + " " + (el.name.empty() ? cg::name_of(el.kind) : el.name);
            const std::uint32_t bw2 = std::min(wide(l2), cw / 2);
            if (x + bw2 > cx + cw) {
                x = cx;
                y += bh + gap;
            }
            if (y + bh >= status_y)
                break;
            button({x, y, bw2, bh}, clip_text(uf, l2, bw2 - 2 * m), Act::CgBtn, 200 + std::uint32_t(i),
                   "el." + std::to_string(i + 1), i == E.sel ? std::optional<Colour>(shade(lit, 55)) : std::nullopt);
            x += bw2 + gap;
        }

        // The picked element and the graphic's own settings.
        y = body_top;
        if (rx + 100 < VW) {
            const std::uint32_t right = VW - m;
            cg::Element* el = E.sel < E.g.elements.size() ? &E.g.elements[E.sel] : nullptr;
            auto ms_text = [](int ms) {
                return ms % 1000 == 0 ? std::to_string(ms / 1000) + " s" : std::to_string(ms) + " ms";
            };
            if (el) {
                put(bf, rx, y, clip_text(bf, std::string(cg::name_of(el->kind)) + ": " + el->name, right - rx), kText);
                y += (text ? bf.line_height() : 14) + gap;
                if (el->kind == cg::Element::Kind::Text) {
                    field({rx, y, right - rx, bh}, CgText, "Text, with {field} for a field");
                    y += bh + gap;
                }
                auto anim_row = [&](const char* what, const cg::Anim& a, std::uint32_t base, const std::string& key) {
                    x = rx;
                    label_at(what, kText);
                    btn(cg::name_of(a.move), base, key + ".move", shade(lit, 45), right);
                    btn(cg::name_of(a.ease), base + 1, key + ".ease", std::nullopt, right);
                    btn("-", base + 2, key + ".shorter", std::nullopt, right);
                    label_at(ms_text(a.duration_ms));
                    btn("+", base + 3, key + ".longer", std::nullopt, right);
                    y += bh + gap;
                    x = rx;
                    label_at("   after", kDim);
                    btn("-", base + 4, key + ".sooner", std::nullopt, right);
                    label_at(ms_text(a.delay_ms));
                    btn("+", base + 5, key + ".later", std::nullopt, right);
                    y += bh + gap;
                };
                anim_row("IN ", el->in, 300, "in");
                anim_row("OUT", el->out, 310, "out");
                x = rx;
                label_at("LOOP", kText);
                btn(cg::name_of(el->loop.kind), 320, "loop", shade(lit, 45), right);
                if (el->loop.kind != cg::LoopKind::None) {
                    btn("-", 321, "loop.faster", std::nullopt, right);
                    label_at(ms_text(el->loop.period_ms));
                    btn("+", 322, "loop.slower", std::nullopt, right);
                    btn("-", 323, "loop.less", std::nullopt, right);
                    label_at(std::to_string(int(el->loop.amount * 100 + 0.5)) + "%");
                    btn("+", 324, "loop.more", std::nullopt, right);
                }
                y += bh + gap;
                x = rx;
                label_at("Move", kText);
                btn("<", 330, "left", std::nullopt, right);
                btn(">", 331, "right", std::nullopt, right);
                btn("^", 332, "up", std::nullopt, right);
                btn("v", 333, "down", std::nullopt, right);
                label_at("Size", kText);
                btn("W-", 334, "narrower", std::nullopt, right);
                btn("W+", 335, "wider", std::nullopt, right);
                btn("H-", 336, "shorter", std::nullopt, right);
                btn("H+", 337, "taller", std::nullopt, right);
                y += bh + gap;
                x = rx;
                btn("Fill " + cg::hex(el->fill), 338, "fill", std::nullopt, right);
                if (el->kind == cg::Element::Kind::Text || el->kind == cg::Element::Kind::Clock) {
                    btn("Text " + cg::hex(el->colour), 339, "colour", std::nullopt, right);
                    btn("A-", 340, "smaller", std::nullopt, right);
                    btn("A+", 341, "bigger", std::nullopt, right);
                    static const char* const kAlign[] = {"Left", "Centre", "Right"};
                    btn(kAlign[int(el->align) % 3], 342, "align", std::nullopt, right);
                }
                y += bh + gap;
                x = rx;
                btn("Layer down", 380, "lower", std::nullopt, right);
                btn("Layer up", 381, "raise", std::nullopt, right);
                btn("Delete", 382, "delete", std::nullopt, right);
                y += bh + m;
            } else {
                put(sf, rx, y, "No element picked. Add a box or text.", kFaint);
                y += lh + m;
            }
            put(bf, rx, y, "THE WHOLE GRAPHIC", kText);
            y += (text ? bf.line_height() : 14) + gap;
            x = rx;
            label_at("Hold", kText);
            btn("-", 350, "hold.less", std::nullopt, right);
            label_at(E.g.hold_ms ? ms_text(E.g.hold_ms) : std::string("until taken out"));
            btn("+", 351, "hold.more", std::nullopt, right);
            y += bh + gap;
            x = rx;
            label_at("Repeat", kText);
            const int rc = E.g.repeat.count;
            btn(rc == 0 ? std::string("once") : rc < 0 ? std::string("forever") : std::to_string(rc) + " more", 352,
                "repeat", std::nullopt, right);
            if (rc != 0) {
                label_at("wait", kDim);
                btn("-", 353, "gap.less", std::nullopt, right);
                label_at(ms_text(E.g.repeat.gap_ms));
                btn("+", 354, "gap.more", std::nullopt, right);
            }
            y += bh + gap;
            if (y + bh < status_y) {
                const std::uint32_t fw = (right - rx - 2 * gap) * 2 / 5;
                field({rx, y, fw, bh}, CgFieldName, "Field");
                field({rx + fw + gap, y, fw, bh}, CgFieldValue, "Its words");
                x = rx + 2 * (fw + gap);
                btn("Set", 360, "field.set", std::nullopt, right + 1);
                y += bh + gap;
            }
            std::string fl;
            for (const auto& [k, val] : E.g.fields)
                fl += (fl.empty() ? "" : "   ") + k + " = " + val;
            for (const auto& l2 : wrap(sf, fl, right - rx))
                if (y + lh < status_y) {
                    put(sf, rx, y, l2, kDim);
                    y += lh;
                }
        }
        put(sf, m, status_y, clip_text(sf, E.status, VW - 2 * m), kAccent);
        break;
    }

    case App::OnAir: {
        if (!po_) {
            put(uf, m, m, "The playout channel isn't running on this console.", kDim);
            break;
        }
        const PlayoutView pv = po_->view();
        const Colour lit = app_colour(App::OnAir);
        const std::uint32_t lh = text ? sf.line_height() : 12;
        const std::uint32_t gap = std::max(4u, m / 2);
        auto wide = [&](const std::string& t2) { return (text ? uf.measure(t2) : std::uint32_t(8 * t2.size())) + 2 * m; };
        auto clock_at = [](std::int64_t ms) {
            const std::time_t t = std::time_t(ms / 1000);
            std::tm tm{};
            localtime_r(&t, &tm);
            char b[16];
            std::snprintf(b, sizeof b, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
            return std::string(b);
        };
        // ---- on air now: tally, title, clock and the progress bar.
        const std::uint32_t top_h = std::max<std::uint32_t>(bh * 3, (text ? bf.line_height() : 14) * 2 + lh * 2 + 3 * m);
        const std::uint32_t tw = std::max(90u, VW / 9);
        const bool playing = pv.state == sched::RunState::Playing, held = pv.state == sched::RunState::Held;
        const Colour tally = playing ? kRed : held ? Colour{230, 160, 20, 255} : Colour{60, 64, 76, 255};
        gfx::fill_rect_bgra(v, {m, m, tw, top_h}, tally);
        {
            const char* word = playing ? "ON AIR" : held ? "HELD" : "OFF";
            if (text)
                bf.draw(v, std::int32_t(m + (tw > bf.measure(word) ? (tw - bf.measure(word)) / 2 : 2)),
                        std::int32_t(m + (top_h + bf.ascender()) / 2 - 1), word, kText);
        }
        const std::uint32_t nx = m + tw + m;
        const std::uint32_t bx = VW > m + 5 * (wide("DROP NEXT") + gap) ? VW - m - 3 * (wide("DROP NEXT") + gap) : nx + 200;
        const std::uint32_t room = bx > nx + m ? bx - nx - m : 0;
        std::uint32_t y = m;
        if (pv.current) {
            put(bf, nx, y, clip_text(bf, pv.current->title.empty() ? pv.current->id : pv.current->title, room), kText);
            y += (text ? bf.line_height() : 14);
            std::string sub = pv.current->category + (pv.current->manual ? "  added by hand" : "  from the schedule");
            sub += "   started " + clock_at(pv.current->due);
            put(sf, nx, y, clip_text(sf, sub, room), kDim);
            y += lh + m / 2;
            const std::string tc = sched::clock_text(pv.position) + " / " + sched::clock_text(pv.current->length) +
                                   "      -" + sched::clock_text(pv.remaining);
            put(bf, nx, y, tc, pv.remaining < 10'000 && playing ? kAccent : kText);
            y += (text ? bf.line_height() : 14) + m / 2;
            const std::uint32_t pw = room;
            gfx::fill_rect_bgra(v, {nx, y, pw, std::max(6u, m / 2)}, {40, 44, 56, 255});
            // An empty rect means "the whole frame" to fill_rect_bgra, so skip a bar at 0.
            const std::uint32_t done =
                pv.current->length > 0 && pv.position > 0
                    ? std::uint32_t(std::uint64_t(pw) * std::uint64_t(pv.position) / std::uint64_t(pv.current->length))
                    : 0;
            if (done > 0)
                gfx::fill_rect_bgra(v, {nx, y, done, std::max(6u, m / 2)}, playing ? kRed : tally);
        } else {
            put(bf, nx, y, "Nothing on air", kDim);
            y += (text ? bf.line_height() : 14);
            put(sf, nx, y, pv.next.empty() ? "The rundown is empty: add from the library or follow the schedule."
                                           : "Press Take to start the channel with the next item.",
                kDim);
        }
        // Transport, two rows of three.
        {
            std::uint32_t b3 = 0;
            for (const char* l : {"TAKE", "SKIP", "RESUME", "DROP NEXT", "STOP", "FOLLOW"})
                b3 = std::max(b3, wide(l));
            std::uint32_t x = bx, yy = m;
            auto tbtn = [&](const std::string& label, std::uint32_t what, const std::string& key, std::optional<Colour> c = std::nullopt) {
                button({x, yy, b3, bh}, label, Act::OnAirBtn, what, key, c);
                x += b3 + gap;
            };
            tbtn("TAKE", 1, "take", shade(kGreen, 70));
            tbtn("SKIP", 2, "skip");
            tbtn(held ? "RESUME" : "HOLD", 4, "hold", held ? std::optional<Colour>(Colour{200, 140, 20, 255}) : std::nullopt);
            x = bx;
            yy += bh + gap;
            tbtn("DROP NEXT", 3, "drop next");
            tbtn("STOP", 5, "stop", shade(kRed, 55));
            tbtn("FOLLOW", 6, "follow", pv.follow ? std::optional<Colour>(shade(lit, 80)) : std::nullopt);
            x = bx;
            yy += bh + gap;
            tbtn("MIRROR", 20, "mirror", share_box_.empty() ? std::nullopt : std::optional<Colour>(shade(lit, 80)));
            const std::uint32_t tx = x;
            const std::string line = share_box_.empty()
                                         ? (pv.follow ? "Following the schedule. " : "Not following the schedule. ") +
                                               std::string("Player: ") + pv.player
                                         : "Mirroring " + share_box_ + ": " + share_note_;
            put(sf, tx, yy + (bh > lh ? (bh - lh) / 2 : 0), clip_text(sf, line, VW > tx + m ? VW - tx - m : 0),
                pv.player == "playing" || pv.player == "off" || pv.player == "held" ? kDim : kAccent);
        }
        // ---- the rundown (left) and the library (right).
        const std::uint32_t y0 = m + top_h + m;
        const std::uint32_t asrun_h = lh * 7 + m;
        const std::uint32_t lw = VW * 58 / 100;
        const std::uint32_t list_bottom = VH > asrun_h + m ? VH - asrun_h - m : y0;
        y = y0;
        put(bf, m, y, "RUNDOWN", kText);
        {
            std::string q = std::to_string(pv.next.size()) + " items, " + sched::clock_text(pv.queued) + " queued";
            if (!pv.next.empty() && pv.current)
                q += ", ends " + clock_at(pv.now + pv.remaining + pv.queued);
            put(sf, m + (text ? bf.measure("RUNDOWN") : 70) + m, y + (text ? bf.line_height() - lh : 0), q, kDim);
        }
        y += (text ? bf.line_height() : 14) + m / 2;
        const std::uint32_t rowh = lh + std::max(4u, m / 2);
        const std::uint32_t edit_h = bh + m;
        const std::uint32_t cx = m + 8 + (text ? sf.measure("00:00:00") : 60) + m;
        const std::uint32_t lx = cx + (text ? sf.measure("00:00:00") : 60) + m;
        const std::uint32_t kx = lw > m + (text ? sf.measure("program  no file") : 110) ? lw - (text ? sf.measure("program  no file") : 110) : lx;
        std::size_t shown = 0;
        for (std::size_t i = 0; i < pv.next.size(); ++i) {
            if (y + rowh + edit_h > list_bottom)
                break;
            const PlayoutRow& r = pv.next[i];
            const bool pick = po_pick_ == int(i);
            const core::Rect rr{m, y, lw - m, rowh - 2};
            gfx::fill_rect_bgra(v, rr, pick ? shade(lit, 45) : (i % 2 ? Colour{30, 33, 43, 255} : Colour{26, 29, 38, 255}));
            if (r.manual)
                gfx::fill_rect_bgra(v, {m, y, 4, rowh - 2}, kAccent);
            put(sf, m + 8, y + 2, clock_at(r.due), kDim);
            put(sf, cx, y + 2, sched::clock_text(r.length), kDim);
            put(sf, lx, y + 2, clip_text(sf, r.title.empty() ? r.id : r.title, kx > lx + m ? kx - lx - m : 0), kText);
            put(sf, kx, y + 2, r.category + (r.ready ? "" : "  no file"), r.ready ? kFaint : kAccent);
            hot(rr, Act::OnAirRow, std::uint32_t(i), "row." + std::to_string(i));
            y += rowh;
            ++shown;
        }
        if (shown < pv.next.size()) {
            put(sf, lx, y, "+" + std::to_string(pv.next.size() - shown) + " more", kFaint);
            y += rowh;
        }
        {
            std::uint32_t x = m;
            const std::uint32_t ey = list_bottom > edit_h ? list_bottom - edit_h + m / 2 : y;
            auto ebtn = [&](const std::string& label, std::uint32_t what, const std::string& key) {
                const std::uint32_t w2 = wide(label);
                if (x + w2 > lw)
                    return;
                button({x, ey, w2, bh}, label, Act::OnAirBtn, what, key);
                x += w2 + gap;
            };
            if (po_pick_ >= 0 && std::size_t(po_pick_) < pv.next.size()) {
                ebtn("Up", 7, "up");
                ebtn("Down", 8, "down");
                ebtn("Remove", 9, "remove");
                ebtn("Play next", 13, "play next");
            } else {
                put(sf, m, ey + (bh - lh) / 2, "Pick a row to move it, remove it or play it next.", kFaint);
            }
        }
        // Library.
        const std::uint32_t rx = lw + m, rw = VW > rx + m ? VW - rx - m : 0;
        y = y0;
        put(bf, rx, y, "LIBRARY", kText);
        y += (text ? bf.line_height() : 14) + m / 2;
        field({rx, y, rw, bh}, OnAirFind, "Search titles");
        y += bh + gap;
        {
            std::uint32_t x = rx;
            const auto cats = sc_->s.library.categories();
            auto chip = [&](const std::string& label, std::uint32_t val, bool on) {
                const std::uint32_t w2 = wide(label);
                if (x + w2 > rx + rw) {
                    x = rx;
                    y += bh * 3 / 4 + gap / 2;
                }
                button({x, y, w2, bh * 3 / 4}, label, Act::OnAirCat, val, "cat." + label,
                       on ? std::optional<Colour>(shade(lit, 70)) : std::nullopt);
                x += w2 + gap / 2;
            };
            chip("All", 0, po_cat_.empty());
            for (std::size_t i = 0; i < cats.size(); ++i)
                chip(cats[i], std::uint32_t(i + 1), po_cat_ == cats[i]);
            y += bh * 3 / 4 + gap;
        }
        const auto lib = onair_library();
        const std::uint32_t nb = wide("Next"), ab = wide("Add");
        const std::uint32_t lrow = std::max(rowh, bh * 3 / 4 + 2);
        const std::size_t per = lrow ? std::max<std::size_t>(1, (list_bottom > y + bh + m ? list_bottom - y - bh - m : lrow) / lrow) : 1;
        const std::size_t pages = (lib.size() + per - 1) / std::max<std::size_t>(per, 1);
        if (po_lib_page_ >= std::max<std::size_t>(pages, 1))
            po_lib_page_ = pages ? pages - 1 : 0;
        for (std::size_t i = po_lib_page_ * per; i < lib.size() && i < (po_lib_page_ + 1) * per; ++i) {
            const sched::Asset& a = *lib[i];
            const std::uint32_t tx2 = rx + (text ? sf.measure("00:00:00") : 60) + m;
            const std::uint32_t bxl = rw > nb + ab + gap ? rx + rw - nb - ab - gap : rx;
            put(sf, rx, y + 2, sched::clock_text(a.length), kDim);
            put(sf, tx2, y + 2, clip_text(sf, a.title.empty() ? a.id : a.title, bxl > tx2 + m ? bxl - tx2 - m : 0), kText);
            button({bxl, y, nb, bh * 3 / 4}, "Next", Act::OnAirLib, std::uint32_t(i * 2 + 1), "lib.next." + a.id);
            button({bxl + nb + gap, y, ab, bh * 3 / 4}, "Add", Act::OnAirLib, std::uint32_t(i * 2), "lib.add." + a.id);
            y += lrow;
        }
        if (lib.empty())
            put(sf, rx, y, "Nothing in the library matches.", kFaint);
        if (pages > 1) {
            const std::uint32_t py2 = list_bottom > bh ? list_bottom - bh : y;
            button({rx, py2, wide("<"), bh}, "<", Act::OnAirBtn, 10, "lib.prev");
            put(sf, rx + wide("<") + gap, py2 + (bh - lh) / 2,
                "page " + std::to_string(po_lib_page_ + 1) + " of " + std::to_string(pages), kDim);
            button({rx + rw - wide(">"), py2, wide(">"), bh}, ">", Act::OnAirBtn, 11, "lib.next");
        }
        // As-run.
        y = list_bottom + m / 2;
        gfx::fill_rect_bgra(v, {m, y, VW - 2 * m, 1}, kFaint);
        y += m / 2;
        put(bf, m, y, "AS-RUN", kText);
        put(sf, m + (text ? bf.measure("AS-RUN") : 60) + m, y + (text ? bf.line_height() - lh : 0),
            cfg_.state_dir.empty() ? "not saved (no state folder)" : "saved a file a day in the as-run folder", kFaint);
        y += (text ? bf.line_height() : 14);
        for (std::size_t i = 0; i < pv.recent.size() && i < 5; ++i) {
            const sched::AsRun& a = pv.recent[i];
            put(sf, m + 8, y, clock_at(a.start), kDim);
            put(sf, cx, y, sched::clock_text(a.played), kDim);
            put(sf, lx, y, clip_text(sf, a.title.empty() ? a.id : a.title, kx > lx + m ? kx - lx - m : 0), kText);
            put(sf, kx, y, a.how + (a.manual ? ", by hand" : ""), a.how == "played" ? kFaint : kAccent);
            y += lh;
        }
        if (pv.recent.empty())
            put(sf, m, y, "Nothing has left air yet.", kFaint);
        break;
    }

    case App::Files: {
        detail::Files& F = *fm_;
        const Colour lit = app_colour(App::Files);
        const std::uint32_t lh = text ? sf.line_height() : 12;
        const std::uint32_t gap = std::max(4u, m / 2);
        const std::uint32_t status_h = lh + m;
        const std::uint32_t xfer_h = 3 * (lh + 4) + gap;
        const std::uint32_t act_h = 2 * (bh + gap);
        auto bw_of = [&](const std::string& s) {
            return (text ? uf.measure(s) : std::uint32_t(8 * s.size())) + 2 * m;
        };
        auto size_text = [](std::uint64_t b) {
            static const char* const units[] = {"B", "KB", "MB", "GB", "TB"};
            double d = double(b);
            int u = 0;
            while (d >= 1024 && u < 4) {
                d /= 1024;
                ++u;
            }
            char out[32];
            std::snprintf(out, sizeof out, u == 0 ? "%.0f %s" : "%.1f %s", d, units[u]);
            return std::string(out);
        };
        auto when_text = [](std::int64_t ms) {
            if (ms <= 0)
                return std::string();
            const std::time_t t = std::time_t(ms / 1000);
            std::tm tm{};
            localtime_r(&t, &tm);
            char out[32];
            std::snprintf(out, sizeof out, "%s %d %d %02d:%02d", kMonthShort[tm.tm_mon], tm.tm_mday, tm.tm_year + 1900,
                          tm.tm_hour, tm.tm_min);
            return std::string(out);
        };

        // Row 1: where to go, and the filter.
        std::uint32_t x = m, y = m;
        struct Nav {
            const char* label;
            std::uint32_t value;
            const char* key;
        };
        for (const Nav& b : {Nav{"Back", 0, "back"}, Nav{"Up", 1, "up"}, Nav{"Refresh", 2, "refresh"}}) {
            const std::uint32_t bw = bw_of(b.label);
            button({x, y, bw, bh}, b.label, Act::FilesBtn, b.value, b.key);
            x += bw + gap;
        }
        const std::uint32_t filter_w = std::max(140u, VW / 5);
        if (VW > x + filter_w + gap + m + 60)
            field({x, y, VW - x - filter_w - gap - m, bh}, FilesPath,
                  F.place().mesh() ? "Its disks: pick one" : "Type a folder and press Enter");
        field({VW > filter_w + m ? VW - filter_w - m : 0, y, filter_w, bh}, FilesFilter, "Filter by name");
        y += bh + gap;
        const std::uint32_t body_top = y;
        const std::uint32_t body_bot = VH > status_h + xfer_h + act_h + m + body_top + bh ? VH - status_h - xfer_h - act_h - m
                                                                                          : body_top + bh;

        // The places: this box, then the mesh's nodes.
        const std::uint32_t left_w = std::max(170u, VW * 19 / 100);
        const auto places = F.places();
        std::uint32_t ly = body_top;
        put(sf, m, ly, "THIS BOX", kFaint);
        ly += lh + 2;
        bool mesh_seen = false;
        auto mesh_header = [&] {
            ly += gap;
            put(sf, m, ly, "MESH", kFaint);
            ly += lh + 2;
            mesh_seen = true;
        };
        const std::uint32_t place_h = std::max(lh + 8, bh * 4 / 5);
        for (std::size_t i = 0; i < places.size(); ++i) {
            const detail::Place& p = places[i];
            if (p.mesh() && !mesh_seen)
                mesh_header();
            if (ly + 2 * place_h + gap > body_bot)
                break;
            const bool here = p.name == F.place().name && p.peer == F.place().peer;
            const std::string label = clip_text(uf, p.relay ? p.name + " (bridge only)" : p.name, left_w - m);
            button({m, ly, left_w, place_h}, label, Act::FilesPlace, std::uint32_t(i), "place." + p.name,
                   here ? std::optional<Colour>(lit) : std::nullopt);
            ly += place_h + 3;
        }
        if (!mesh_seen) {
            mesh_header();
            put(sf, m, ly, F.mesh_ready() ? "No nodes yet" : "The mesh isn't set up", kDim);
            ly += lh + 4;
        }
        if (ly + place_h <= body_bot)
            button({m, ly, left_w, place_h}, "Find nodes", Act::FilesBtn, 3, "findnodes");

        // The folder: a header that sorts, then one row per item.
        const std::uint32_t lx = m + left_w + m;
        const std::uint32_t lw = VW > lx + m ? VW - lx - m : 0;
        const std::uint32_t box_w = lh + 6;
        const std::uint32_t size_w = text ? sf.measure("1023.9 MB") + m : 90;
        const std::uint32_t date_w = text ? sf.measure("Sep 30 2026 23:59") + m : 140;
        const std::uint32_t kind_w = text ? sf.measure("project") + m : 70;
        const std::uint32_t name_w = lw > box_w + size_w + date_w + kind_w ? lw - box_w - size_w - date_w - kind_w : 60;
        const std::uint32_t name_x = lx + box_w, size_x = name_x + name_w, date_x = size_x + size_w,
                            kind_x = date_x + date_w;
        auto sort_label = [&](const char* label, detail::SortBy by) {
            std::string s = label;
            if (F.sort == by)
                s += F.descending ? " v" : " ^";
            return s;
        };
        const std::uint32_t head_h = lh + 8;
        button({name_x, body_top, name_w - 2, head_h}, sort_label("Name", detail::SortBy::Name), Act::FilesBtn, 4,
               "sort.name", F.sort == detail::SortBy::Name ? std::optional<Colour>(kTitleOn) : std::nullopt);
        button({size_x, body_top, size_w - 2, head_h}, sort_label("Size", detail::SortBy::Size), Act::FilesBtn, 5,
               "sort.size", F.sort == detail::SortBy::Size ? std::optional<Colour>(kTitleOn) : std::nullopt);
        button({date_x, body_top, date_w - 2, head_h}, sort_label("Modified", detail::SortBy::Date), Act::FilesBtn, 6,
               "sort.date", F.sort == detail::SortBy::Date ? std::optional<Colour>(kTitleOn) : std::nullopt);
        put(sf, kind_x + m / 2, body_top + 4, "Kind", kDim);

        const std::uint32_t row_h = lh + 6;
        const std::uint32_t list_top = body_top + head_h + 3;
        const std::uint32_t foot_h = bh;
        const std::uint32_t fit = body_bot > list_top + foot_h + gap ? (body_bot - list_top - foot_h - gap) / row_h : 0;
        const auto shown = F.shown();
        if (files_top_ + fit > shown.size())
            files_top_ = shown.size() > fit ? shown.size() - fit : 0;
        std::uint32_t ry = list_top;
        if (F.listing()) {
            put(sf, name_x, ry + 3, "Opening " + F.place().name + "...", kDim);
        } else if (shown.empty()) {
            put(sf, name_x, ry + 3, F.filter.empty() ? "Nothing here" : "Nothing here matches the filter", kDim);
        }
        for (std::size_t k = files_top_; !F.listing() && k < shown.size() && k < files_top_ + fit; ++k) {
            const detail::FileRow& r = F.rows()[shown[k]];
            const bool on = F.picked.count(r.path) != 0;
            if (on)
                gfx::fill_rect_bgra(v, {lx, ry, lw, row_h}, shade(lit, 42));
            else if (k % 2 == 1)
                gfx::fill_rect_bgra(v, {lx, ry, lw, row_h}, {26, 29, 38, 255});
            const core::Rect box{lx + 3, ry + 3, row_h - 6, row_h - 6};
            gfx::fill_rect_bgra(v, box, on ? lit : kField);
            frame_rect(v, box, 1, on ? kText : kBorderOff);
            hot({lx, ry, box_w, row_h}, Act::FilesPick, std::uint32_t(shown[k]), "pick." + r.name);
            const Colour nc = r.dir ? lit : kText;
            put(sf, name_x + m / 2, ry + 3, clip_text(sf, r.dir ? r.name + "/" : r.name, name_w - m), nc);
            if (!r.dir || r.size)
                put(sf, size_x + m / 2, ry + 3, r.dir ? size_text(r.size) + " free" : size_text(r.size), kDim);
            put(sf, date_x + m / 2, ry + 3, when_text(r.mtime_ms), kDim);
            put(sf, kind_x + m / 2, ry + 3, r.kind, kFaint);
            hot({name_x, ry, lw - box_w, row_h}, Act::FilesRow, std::uint32_t(shown[k]), "row." + r.name);
            ry += row_h;
        }
        {
            const std::uint32_t fy = body_bot - foot_h;
            std::string count;
            if (!shown.empty())
                count = std::to_string(files_top_ + 1) + "-" + std::to_string(std::min(shown.size(), files_top_ + fit)) +
                        " of " + std::to_string(shown.size()) +
                        (F.picked.empty() ? std::string() : ", " + std::to_string(F.picked.size()) + " picked");
            put(sf, lx, fy + (bh > lh ? (bh - lh) / 2 : 0), count, kDim);
            std::uint32_t fx = lx + lw;
            for (const Nav& b : {Nav{F.picked.empty() ? "Pick all" : "Clear picks", 20, "pickall"},
                                 Nav{"Page down", 8, "pagedown"}, Nav{"Page up", 7, "pageup"}}) {
                const std::uint32_t bw = bw_of(b.label);
                if (fx < lx + bw + gap)
                    break;
                fx -= bw;
                button({fx, fy, bw, foot_h}, b.label, Act::FilesBtn, b.value, b.key);
                fx -= gap;
            }
        }

        // What to do with the picked files.
        static const char* const cats[] = {"program", "promo", "ad", "psa", "music", "id"};
        y = body_bot + m;
        x = m;
        auto act = [&](const std::string& label, std::uint32_t value, const std::string& key, bool on = false) {
            const std::uint32_t bw = bw_of(label);
            if (x + bw > VW)
                return;
            button({x, y, bw, bh}, label, Act::FilesBtn, value, key, on ? std::optional<Colour>(lit) : std::nullopt);
            x += bw + gap;
        };
        put(sf, x, y + (bh > lh ? (bh - lh) / 2 : 0), "Ingest as", kDim);
        x += (text ? sf.measure("Ingest as") : 70) + gap;
        for (std::uint32_t i = 0; i < 6; ++i)
            act(cats[i], 30 + i, std::string("cat.") + cats[i], files_cat_ == cats[i]);
        x += gap;
        act("Ingest", 10, "ingest");
        act("Add to schedule", 11, "addlib");
        act("Open in Star Edit", 19, "staredit");
        act(F.auto_ingest ? "Watching for new files" : "Watch for new files", 18, "watch", F.auto_ingest);
        y += bh + gap;
        x = m;
        std::vector<const detail::Place*> nodes;
        for (const auto& p : places)
            if (p.mesh())
                nodes.push_back(&p);
        if (F.place().mesh()) {
            act("Copy here", 12, "copyhere");
            act("Keep in sync here", 40, "keepsync");
        }
        act(nodes.empty() ? std::string("Send to: no nodes") : "Send to: " + nodes[files_node_ % nodes.size()]->name, 14,
            "sendto");
        act("Send", 13, "send");
        x += gap;
        {
            const std::uint32_t name_box = std::max(140u, VW / 7);
            if (x + name_box < VW) {
                field({x, y, name_box, bh}, FilesName, "New name");
                x += name_box + gap;
            }
        }
        act("New folder", 15, "newfolder");
        act("Rename", 16, "rename");
        act("To trash", 17, "trash");

        // The jobs, newest first.
        y += bh + gap;
        const auto xfers = F.transfers();
        const std::uint32_t bar_w = std::max(90u, VW / 10);
        int shown_x = 0;
        for (auto it = xfers.rbegin(); it != xfers.rend() && shown_x < 3; ++it, ++shown_x) {
            const detail::Transfer& t = *it;
            const std::uint32_t ty = y + std::uint32_t(shown_x) * (lh + 4);
            gfx::fill_rect_bgra(v, {m, ty + 2, bar_w, lh - 2}, kField);
            Colour c = kAccent;
            std::uint64_t done = t.done, total = t.total;
            if (t.state == detail::Transfer::State::Done) {
                c = kGreen;
                done = total = 1;
            } else if (t.state == detail::Transfer::State::Failed) {
                c = kRed;
                done = total = 1;
            }
            if (total && bar_w * done / total > 0) // 0 wide would mean the whole window
                gfx::fill_rect_bgra(v, {m, ty + 2, std::uint32_t(std::min<std::uint64_t>(bar_w, bar_w * done / total)), lh - 2},
                                    c);
            std::string line = t.what;
            if (t.state == detail::Transfer::State::Waiting)
                line += ": waiting";
            else if (t.state == detail::Transfer::State::Running && t.total)
                line += ": " + std::to_string(t.done * 100 / t.total) + "%";
            else if (!t.note.empty())
                line += ": " + t.note;
            put(sf, m + bar_w + m, ty, clip_text(sf, line, VW > bar_w + 3 * m ? VW - bar_w - 3 * m : 0),
                t.state == detail::Transfer::State::Failed ? kRed : kDim);
        }
        put(sf, m, VH - status_h + m / 2, clip_text(sf, F.status, VW - 2 * m), kDim);
        break;
    }

    case App::Health: {
        static std::string kernel = [] {
            utsname u{};
            return uname(&u) == 0 ? std::string(u.release) : std::string("?");
        }();
        static std::int64_t when = -1000;
        static std::string uptime, load, memory;
        if (frame_ - when >= 30) { // about once a second
            when = frame_;
            const double up = std::atof(read_first_line("/proc/uptime").c_str());
            char b[64];
            std::snprintf(b, sizeof b, "%dh %02dm %02ds", int(up / 3600), int(up / 60) % 60, int(up) % 60);
            uptime = b;
            std::istringstream ls(read_first_line("/proc/loadavg"));
            std::string a1, a5, a15;
            ls >> a1 >> a5 >> a15;
            load = a1 + "  " + a5 + "  " + a15;
            std::ifstream mi("/proc/meminfo");
            std::string k;
            long total = 0, avail = 0, val = 0;
            std::string unit;
            while (mi >> k >> val >> unit) {
                if (k == "MemTotal:")
                    total = val;
                else if (k == "MemAvailable:")
                    avail = val;
            }
            std::snprintf(b, sizeof b, "%ld MB used of %ld MB", (total - avail) / 1024, total / 1024);
            memory = total ? b : "?";
        }
        char tick[32];
        std::snprintf(tick, sizeof tick, "%.1f ms", double(st.tick_us) / 1000.0);
        std::vector<std::pair<std::string, std::string>> rows = {
            {"Self-test", st.selftest.empty() ? "not run" : st.selftest},
            {"Picture", st.format},
            {"Frames run", std::to_string(st.frames)},
            {"Late frames", std::to_string(st.late)},
            {"Engine work per frame", tick},
            {"Browser input", st.browser},
            {"Screen", cfg_.screen.empty() ? "none" : cfg_.screen},
            {"Up time", uptime},
            {"Load (1, 5, 15 min)", load},
            {"Memory", memory},
            {"CPUs", cpu_plan_line.empty() ? "shared, not planned" : cpu_plan_line},
            {"Media cache, next 24 h", cache_ ? cache_report_.summary() : "off"},
            {"Self-healing", heal_summary()},
            {"Standby engine", standby_summary()},
            {"Aircheck", aircheck_line_},
            {"Kernel", kernel},
        };
        // The studio comes right after the self-test: what this box belongs to, and what it adds up to.
        const auto srows = studio_rows();
        rows.insert(rows.begin() + 1, srows.begin(), srows.end());
        std::uint32_t y = m;
        const std::uint32_t rh = (text ? uf.line_height() : 14) + m;
        const std::uint32_t col = std::min(VW / 2, std::max(160u, VW * 9 / 20));
        for (const auto& [k, val] : rows) {
            if (y + rh > VH)
                break;
            Colour c = kText;
            if (k == "Self-test")
                c = val == "passed" ? kGreen : val == "FAILED" ? kRed : kAccent;
            if (k == "Late frames" && val != "0")
                c = kAccent;
            put(sf, m, y + (rh - (text ? sf.line_height() : 12)) / 2, k, kDim);
            put(uf, col, y + (rh - (text ? uf.line_height() : 14)) / 2, val, c);
            gfx::fill_rect_bgra(v, {m, y + rh - 1, VW - 2 * m, 1}, {34, 37, 48, 255});
            y += rh;
        }
        break;
    }
    }
}

// --- chat cards ------------------------------------------------------------------------

struct Desktop::ChatPic {
    std::string key;   // the graphic it was made from
    cg::Graphic g;
    cg::Renderer r;
    std::int64_t t0 = 0;
};

std::uint32_t Desktop::draw_widget(Frame& v, const json::Value& c, std::uint32_t x, std::uint32_t y,
                                   std::uint32_t w, const Switcher& sw, bool measure, core::Rect at,
                                   std::uint64_t line_n) {
    auto& uf = *f_->ui;
    auto& sf = *f_->small;
    auto& bf = *f_->bold;
    const bool text = uf.ok() && !measure;
    const std::uint32_t m = std::max(8u, H_ / 100);
    const std::uint32_t bh = std::max(26u, H_ / 32);
    const std::uint32_t lh = uf.ok() ? sf.line_height() : 12;
    const std::uint32_t VW = v.desc.width, VH = v.desc.height;
    auto put = [&](gfx::TextRenderer& t, std::uint32_t px, std::uint32_t py, const std::string& s, Colour col) {
        if (text)
            t.draw(v, std::int32_t(px), std::int32_t(py + t.ascender()), s, col);
    };
    auto fit = [&](gfx::TextRenderer& t, std::string s, std::uint32_t room) {
        if (!uf.ok())
            return s;
        while (!s.empty() && t.measure(s) > room) {
            s.pop_back();
            while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80)
                s.pop_back();
            if (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0xC0)
                s.pop_back();
        }
        return s;
    };
    auto fill = [&](core::Rect r, Colour col) {
        // An empty rectangle means "all of it" to fill_rect_bgra: skip it here
        // (a progress bar at 0% would paint the whole screen).
        if (!measure && r.w > 0 && r.h > 0 && r.x < VW && r.y < VH)
            gfx::fill_rect_bgra(v, {r.x, r.y, std::min(r.w, VW - r.x), std::min(r.h, VH - r.y)}, col);
    };
    const std::string kind = c["kind"].str();
    const std::uint32_t inner = w > 2 * m ? w - 2 * m : w;
    std::uint32_t cy = y + m / 2;
    // The card's frame comes last (its height is known then); the body first.
    if (!measure)
        fill({x, y, w, 1}, kField); // placeholder, overdrawn below
    const std::uint32_t head_h = (uf.ok() ? bf.line_height() : 14) + m / 2;
    const std::uint32_t body_top = y + head_h + m / 2;
    cy = body_top;

    struct Btn {
        std::string label, action;
        json::Value args;
    };
    std::vector<Btn> btns;

    if (kind == "schedule") {
        std::string head = c["date"].str();
        if (!c["recipe"].str().empty())
            head += "   recipe " + c["recipe"].str();
        if (c["gap_ms"].as_int(0) > 0)
            head += "   " + std::to_string(c["gap_ms"].as_int(0) / 1000) + " s not filled";
        put(sf, x + m, cy, fit(sf, head, inner), kDim);
        cy += lh;
        const json::Value& rows = c["rows"];
        const std::size_t show = std::min<std::size_t>(rows.size(), 8);
        const std::uint32_t cw = uf.ok() ? sf.measure("00:00:00  ") : 70;
        for (std::size_t i = 0; i < show; ++i) {
            const json::Value& r = rows.items()[i];
            put(sf, x + m, cy, r["at"].str(), kText);
            put(sf, x + m + cw, cy, r["length"].str(), kFaint);
            put(sf, x + m + 2 * cw, cy, fit(sf, r["title"].str(), inner > 2 * cw ? inner - 2 * cw : 0),
                r["category"].str() == "spot" || r["category"].str() == "promo" ? kAccent : kText);
            cy += lh;
        }
        if (rows.size() > show) {
            put(sf, x + m, cy, std::to_string(rows.size() - show) + " more in the hour log", kFaint);
            cy += lh;
        }
        if (rows.size() == 0) {
            put(sf, x + m, cy, "Nothing planned in this hour", kFaint);
            cy += lh;
        }
        const json::Value& warn = c["warnings"];
        for (std::size_t i = 0; i < warn.size() && i < 2; ++i, cy += lh)
            put(sf, x + m, cy, fit(sf, "! " + warn.items()[i].str(), inner), kAccent);
        json::Value a = json::Value::object();
        a["day"] = c["day"].str();
        a["hour"] = c["hour"].as_int(0);
        btns.push_back({"Open hour log", "window.open.hourlog", a});
    } else if (kind == "week") {
        static const char* const kShort[7] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
        const std::uint32_t lw = uf.ok() ? sf.measure("Wed ") + m / 2 : 36;
        const std::uint32_t cell = inner > lw ? (inner - lw) / 24 : 1;
        const json::Value& days = c["days"];
        put(sf, x + m, cy, "Week of " + c["monday"].str() + ", hours 0 to 23", kDim);
        cy += lh;
        for (std::size_t d = 0; d < 7; ++d) {
            put(sf, x + m, cy, kShort[d], kDim);
            static const json::Value kNone;
            const json::Value& hours = d < days.size() ? days.items()[d]["hours"] : kNone;
            for (std::size_t h = 0; h < 24; ++h) {
                const std::string r = h < hours.size() ? hours.items()[h].str() : std::string();
                Colour col = kField;
                if (!r.empty()) {
                    std::uint32_t hsh = 2166136261u;
                    for (char ch : r)
                        hsh = (hsh ^ std::uint8_t(ch)) * 16777619u;
                    col = {std::uint8_t(60 + hsh % 150), std::uint8_t(60 + (hsh >> 8) % 150),
                           std::uint8_t(60 + (hsh >> 16) % 150), 255};
                }
                fill({x + m + lw + std::uint32_t(h) * cell, cy + 1, cell > 1 ? cell - 1 : 1, lh > 3 ? lh - 3 : lh}, col);
            }
            cy += lh;
        }
        btns.push_back({"Open week grid", "window.open", [] {
                            json::Value a = json::Value::object();
                            a["app"] = "grid";
                            return a;
                        }()});
    } else if (kind == "preview") {
        const std::string src = c["source"].str();
        const std::uint32_t pw = std::min(inner, std::max(160u, VW / 3));
        const std::uint32_t ph = pw * 9 / 16;
        if (!measure) {
            const FrameRef& f = src == "preview" ? sw.preview() : sw.program();
            const core::Rect area{x + m, cy, pw, ph};
            if (area.y + area.h <= VH && area.x + area.w <= VW) {
                if (f)
                    blit_scaled(*f, v, area);
                else
                    gfx::fill_rect_bgra(v, area, {0, 0, 0, 255});
                frame_rect(v, area, 2, src == "preview" ? kGreen : kRed);
            }
        }
        cy += ph + m / 2;
        std::string line = "Program: " + c["program"].str() + "   Preview: " + c["preview"].str();
        if (!c["cg"].str().empty())
            line += "   CG: " + c["cg"].str() + " (" + c["cg_phase"].str() + ")";
        put(sf, x + m, cy, fit(sf, line, inner), kDim);
        cy += lh;
        if (src == "preview") {
            json::Value cut = json::Value::object(), dis = json::Value::object();
            cut["kind"] = "cut";
            dis["kind"] = "auto";
            btns.push_back({"Cut to air", "switcher.transition", cut});
            btns.push_back({"Dissolve", "switcher.transition", dis});
        } else {
            json::Value a = json::Value::object();
            a["app"] = "multiviewer";
            btns.push_back({"Open multiviewer", "window.open", a});
        }
    } else if (kind == "graphic") {
        const std::uint32_t pw = std::min(inner, std::max(160u, VW / 3));
        const std::uint32_t ph = pw * 9 / 16;
        if (!measure) {
            auto& pic = chat_pics_[line_n];
            const std::string key = json::dump(c["graphic"]);
            if (!pic || pic->key != key) {
                pic = std::make_shared<ChatPic>();
                pic->key = key;
                std::string err;
                if (auto g = cg::from_json(c["graphic"], &err))
                    pic->g = std::move(*g);
                pic->t0 = frame_;
            }
            const core::Rect area{x + m, cy, pw, ph};
            if (area.y + area.h <= VH && area.x + area.w <= VW && pw > 8 && ph > 8) {
                const std::uint32_t sq = std::max(6u, ph / 12);
                for (std::uint32_t yy = 0; yy < ph; yy += sq)
                    for (std::uint32_t xx = 0; xx < pw; xx += sq)
                        gfx::fill_rect_bgra(v, {area.x + xx, area.y + yy, std::min(sq, pw - xx), std::min(sq, ph - yy)},
                                            ((xx / sq + yy / sq) % 2) ? Colour{48, 52, 62, 255} : Colour{36, 40, 48, 255});
                gfx::Image img(pw, ph);
                const double clock = double(frame_ - pic->t0) * 1000.0 / 30.0;
                pic->r.draw(pic->g, {}, cg::Phase::On, 0, clock, img);
                gfx::draw_image(v, img, std::int32_t(area.x), std::int32_t(area.y));
                frame_rect(v, area, 1, kBorderOff);
            }
            // Keep only the newest few pictures.
            while (chat_pics_.size() > 8)
                chat_pics_.erase(chat_pics_.begin());
        }
        cy += ph + m / 2;
        const std::string phase = c["phase"].str();
        put(sf, x + m, cy, phase == "off" ? "Not on air" : "On the CG channel: " + phase,
            phase == "off" ? kDim : kRed);
        cy += lh;
        json::Value in = json::Value::object();
        in["graphic"] = c["graphic"];
        btns.push_back({"Edit", "cg.edit", c["graphic"]});
        btns.push_back({"Take in", "cg.take_in", in});
        btns.push_back({"Take out", "cg.take_out", json::Value::object()});
    } else if (kind == "transfers" || kind == "render") {
        const json::Value& items = c["items"];
        if (items.size() == 0) {
            put(sf, x + m, cy, kind == "render" ? "No render jobs" : "No copies or sends yet", kFaint);
            cy += lh;
        }
        for (std::size_t i = 0; i < items.size() && i < 6; ++i) {
            const json::Value& t = items.items()[i];
            const std::string state = t["state"].str();
            const double total = t["total"].as_number(0), done = t["done"].as_number(0);
            const double frac = total > 0 ? std::clamp(done / total, 0.0, 1.0)
                                          : (state == "done" ? 1.0 : t["progress"].as_number(0));
            const std::uint32_t barw = std::max(80u, inner / 4);
            const std::string label = t["what"].is_string() ? t["what"].str() : t["name"].str();
            put(sf, x + m, cy, fit(sf, label, inner > barw + m ? inner - barw - m : 0), kText);
            const std::uint32_t bx = x + m + (inner > barw ? inner - barw : 0);
            fill({bx, cy + lh / 4, barw, lh / 2}, kField);
            fill({bx, cy + lh / 4, std::uint32_t(barw * frac), lh / 2},
                 state == "failed" ? kRed : state == "done" ? kGreen : kAccent);
            cy += lh;
            std::string sub = state;
            if (total > 0 && state != "done")
                sub += "  " + std::to_string(int(frac * 100 + 0.5)) + "%";
            if (!t["note"].str().empty())
                sub += "  " + t["note"].str();
            put(sf, x + m + m, cy, fit(sf, sub, inner > m ? inner - m : 0), state == "failed" ? kRed : kFaint);
            cy += lh;
        }
        json::Value a = json::Value::object();
        a["app"] = kind == "render" ? "star_edit" : "files";
        btns.push_back({kind == "render" ? "Open Star Edit" : "Open Files", "window.open", a});
        if (kind == "render")
            for (const auto& t : items.items())
                if (t["state"].str() == "running" || t["state"].str() == "queued") {
                    json::Value stop = json::Value::object();
                    stop["id"] = t["id"];
                    btns.push_back({"Stop render", "render.cancel", stop});
                    break;
                }
    } else {
        put(sf, x + m, cy, "A card of a kind this console doesn't know", kFaint);
        cy += lh;
    }

    // Buttons.
    if (!btns.empty()) {
        cy += m / 2;
        std::uint32_t bx = x + m;
        for (const Btn& b : btns) {
            const std::uint32_t bw = (uf.ok() ? uf.measure(b.label) : 8 * std::uint32_t(b.label.size())) + 2 * m;
            if (bx + bw > x + w)
                break;
            const core::Rect r{bx, cy, bw, bh};
            if (!measure && r.y + r.h <= VH) {
                const bool hover = inside({r.x + at.x, r.y + at.y, r.w, r.h}, px_, py_);
                gfx::fill_rect_bgra(v, r, hover ? kBtnHover : kBtn);
                if (text) {
                    const std::uint32_t tw = uf.measure(b.label);
                    uf.draw(v, std::int32_t(r.x + (r.w - tw) / 2), std::int32_t(r.y + (r.h + uf.ascender()) / 2 - 1),
                            b.label, kText);
                }
                const std::uint32_t idx = std::uint32_t(chat_btns_.size());
                chat_btns_.push_back({b.action, b.args, b.label});
                hot_.push_back({{r.x + at.x, r.y + at.y, r.w, r.h}, int(App::Assistant), Act::AssistBtn, 100 + idx,
                                "assistant.card" + std::to_string(line_n) + "." + lower(b.label)});
            }
            bx += bw + m / 2;
        }
        cy += bh;
    }
    cy += m / 2;
    const std::uint32_t h = cy - y;
    if (!measure && y + h <= VH) {
        // The header over the body: a coloured strip and the title.
        static const std::pair<const char*, Colour> kTone[] = {
            {"schedule", {40, 120, 200, 255}}, {"week", {40, 120, 200, 255}}, {"preview", {200, 40, 50, 255}},
            {"graphic", {230, 70, 150, 255}},  {"transfers", {30, 150, 90, 255}}, {"render", {150, 90, 220, 255}}};
        Colour tone = kAccent;
        for (const auto& [k, col] : kTone)
            if (kind == k)
                tone = col;
        gfx::fill_rect_bgra(v, {x, y, 4, h}, tone);
        frame_rect(v, {x, y, w, h}, 1, kBorderOff);
        gfx::fill_rect_bgra(v, {x + 4, y + 1, w > 5 ? w - 5 : 0, head_h - 1}, kTitleOff);
        put(bf, x + m, y + m / 4, fit(bf, c["title"].str(), inner), kText);
    }
    return h;
}

void Desktop::draw_taskbar(Frame& s, const State& st) {
    const core::Rect a = desktop_area();
    const std::uint32_t tb = H_ - a.h, y0 = a.h;
    gfx::fill_rect_bgra(s, {0, y0, W_, tb}, kBar);
    gfx::fill_rect_bgra(s, {0, y0, W_, 1}, kBarLine);
    auto& uf = *f_->ui;
    auto& bf = *f_->bold;
    auto& sf = *f_->small;
    const bool text = uf.ok();
    auto mid = [&](gfx::TextRenderer& t, std::uint32_t top, std::uint32_t h) {
        return std::int32_t(top + (h + t.ascender()) / 2 - 1);
    };

    // PLAY PLAY: opens the launcher.
    // The Titanium logo when the artwork is installed, else a play triangle
    // and the name.
    const std::string start = "PLAY PLAY";
    const gfx::Image* logo = Brand::get().logo(std::max(8u, tb / 2));
    const std::uint32_t tri = tb * 2 / 5;
    const std::uint32_t sw = logo ? logo->width + tb * 2 / 3 : (text ? bf.measure(start) : 90) + tri + tb;
    const core::Rect sb{0, y0 + 1, sw, tb - 1};
    const bool hover = inside(sb, px_, py_);
    gfx::fill_rect_bgra(s, sb, launcher_ ? Colour{74, 38, 8, 255} : hover ? kBtnHover : Colour{24, 27, 34, 255});
    if (logo) {
        gfx::draw_image(s, *logo, std::int32_t(tb / 3), std::int32_t(y0 + (tb - logo->height) / 2));
    } else {
        const std::uint32_t tx = tb / 3, ty = y0 + (tb - tri) / 2;
        for (std::uint32_t i = 0; i < tri; ++i) {
            const std::uint32_t half = i < tri / 2 ? i : tri - i;
            gfx::fill_rect_bgra(s, {tx, ty + i, half * 2 / 1 + 1, 1}, kAccent);
        }
        if (text)
            bf.draw(s, std::int32_t(tx + tri + tb / 4), mid(bf, y0, tb), start, kText);
    }
    hot_.push_back({sb, -1, Act::Start, 0, "start"});

    // Right side, from the right edge: the clock, alerts, the load meters,
    // then the status lights.
    std::int32_t right = std::int32_t(W_) - std::int32_t(tb / 3);
    if (text) {
        std::time_t now = std::time(nullptr);
        std::tm tm{};
        localtime_r(&now, &tm);
        const std::string clock = clock_text(tm, set_.clock_24h, set_.clock_seconds);
        const std::uint32_t cw = uf.measure(clock);
        right -= std::int32_t(cw);
        uf.draw(s, right, mid(uf, y0, tb), clock, kText);
        if (set_.clock_date) {
            const std::string date = date_text(tm);
            right -= std::int32_t(sf.measure(date) + tb / 5);
            sf.draw(s, right, mid(sf, y0, tb), date, kDim);
        }
        right -= std::int32_t(tb / 2);

        // Alerts: how many there are, coloured by the worst; a click lists them.
        {
            bool err = false, warn = false;
            for (const Alert& al : alerts_) {
                err |= al.level == "error";
                warn |= al.level == "warning";
            }
            const std::size_t fresh = alerts_.size() > alerts_seen_ ? alerts_.size() - alerts_seen_ : 0;
            const Colour c = alerts_.empty() ? Colour{50, 54, 66, 255} : err ? kRed : warn ? kAccent : kDim;
            const std::string label = alerts_.empty() ? "ALERTS" : "ALERTS " + std::to_string(alerts_.size());
            const std::uint32_t lw = sf.measure(label);
            const std::uint32_t d = tb / 4;
            const std::uint32_t bw = lw + d + d / 2 + tb / 3;
            right -= std::int32_t(bw);
            const core::Rect ab{std::uint32_t(right), y0 + 1, bw, tb - 1};
            if (alerts_open_ || inside(ab, px_, py_))
                gfx::fill_rect_bgra(s, ab, kBtnHover);
            const std::uint32_t dx = ab.x + tb / 6;
            gfx::fill_rect_bgra(s, {dx, y0 + (tb - d) / 2, d, d}, c);
            if (fresh > 0)
                frame_rect(s, {dx > 2 ? dx - 2 : 0, y0 + (tb - d) / 2 - 2, d + 4, d + 4}, 1, kText);
            sf.draw(s, std::int32_t(dx + d + d / 2), mid(sf, y0, tb), label, alerts_.empty() ? kFaint : kText);
            hot_.push_back({ab, -1, Act::Tray, 0, "tray.alerts"});
            right -= std::int32_t(tb / 3);
        }

        // CPU and GPU meters: a small bar each, green, then amber, then red.
        auto meter = [&](const std::string& label, int pct, const std::string& key) {
            const std::uint32_t bar_w = tb, bar_h = tb / 5;
            const std::string v = pct < 0 ? "--" : std::to_string(pct) + "%";
            const std::uint32_t lw = sf.measure(label + " 100%");
            const std::uint32_t w2 = lw + bar_w + tb / 4;
            right -= std::int32_t(w2);
            const core::Rect mr{std::uint32_t(right), y0 + 1, w2, tb - 1};
            if (inside(mr, px_, py_))
                gfx::fill_rect_bgra(s, mr, kBtnHover);
            sf.draw(s, right, mid(sf, y0, tb), label + " " + v, pct < 0 ? kFaint : kText);
            const std::uint32_t bx = std::uint32_t(right) + lw + tb / 8, by = y0 + (tb - bar_h) / 2;
            gfx::fill_rect_bgra(s, {bx, by, bar_w, bar_h}, Colour{50, 54, 66, 255});
            if (pct > 0) {
                const Colour c = pct >= set_.cpu_alert_pct ? kRed : pct >= 70 ? kAccent : kGreen;
                gfx::fill_rect_bgra(s, {bx, by, std::max(1u, bar_w * std::uint32_t(std::min(pct, 100)) / 100), bar_h}, c);
            }
            hot_.push_back({mr, -1, Act::Tray, 2, key});
            right -= std::int32_t(tb / 3);
        };
        if (load_->gpu() >= 0)
            meter("GPU", load_->gpu(), "tray.gpu");
        meter("CPU", load_->cpu(), "tray.cpu");
        right -= std::int32_t(tb / 6);
        auto light = [&](const std::string& label, Colour dot, bool lit) {
            const std::uint32_t lw = sf.measure(label);
            const std::uint32_t d = tb / 4;
            right -= std::int32_t(lw);
            sf.draw(s, right, mid(sf, y0, tb), label, lit ? kText : kFaint);
            right -= std::int32_t(d + d / 2);
            gfx::fill_rect_bgra(s, {std::uint32_t(right), y0 + (tb - d) / 2, d, d}, lit ? dot : Colour{50, 54, 66, 255});
            right -= std::int32_t(tb / 2);
        };
        const Colour test = st.selftest == "passed" ? kGreen : st.selftest == "FAILED" ? kRed : kFaint;
        light("SELF-TEST", test, !st.selftest.empty());
        light("CRAWL", kAccent, st.crawl);
        light("L3", kAccent, st.lower_third);
        light("PVW " + (st.preview < st.sources.size() ? st.sources[st.preview] : std::string("?")), kGreen, true);
        light("PGM " + (st.program < st.sources.size() ? st.sources[st.program] : std::string("?")), kRed, true);
        if (st.filler)
            light("FILLER ON AIR", kRed, true);
    }

    // One button per window, in the order they were opened.
    std::vector<const Win*> order;
    for (const auto& w : wins_)
        order.push_back(w.get());
    std::sort(order.begin(), order.end(), [](const Win* p, const Win* q) { return p->order < q->order; });
    const std::int32_t x0 = std::int32_t(sw + tb / 4);
    const std::int32_t room = right - x0;
    if (order.empty() || room <= 0)
        return;
    const std::uint32_t each = std::min<std::uint32_t>(tb * 5, std::uint32_t(room) / std::uint32_t(order.size()));
    const auto f = focused();
    for (std::size_t i = 0; i < order.size(); ++i) {
        const Win& w = *order[i];
        const core::Rect b{std::uint32_t(x0) + std::uint32_t(i) * each, y0 + 1, each > 4 ? each - 4 : each, tb - 1};
        const bool active = f && *f == w.app && !w.minimized;
        const bool hov = inside(b, px_, py_);
        gfx::fill_rect_bgra(s, b, active ? Colour{48, 53, 70, 255} : hov ? kBtnHover : kBar);
        if (active)
            gfx::fill_rect_bgra(s, {b.x, b.y + b.h - 3, b.w, 3}, kAccent);
        else if (!w.minimized)
            gfx::fill_rect_bgra(s, {b.x + b.w / 3, b.y + b.h - 3, b.w / 3, 3}, kFaint);
        const std::uint32_t is = tb / 2, iy = y0 + (tb - is) / 2;
        draw_app_icon(s, w.app, b.x + is / 2, iy, is, *f_->icon);
        if (text) {
            std::string name = app_name(w.app);
            const std::uint32_t avail = b.w > 2 * is ? b.w - 2 * is : 0;
            while (!name.empty() && uf.measure(name) > avail)
                name.pop_back();
            uf.draw(s, std::int32_t(b.x + is * 2), mid(uf, y0, tb), name, w.minimized ? kDim : kText);
        }
        hot_.push_back({b, -1, Act::Task, std::uint32_t(w.app), "task." + lower(app_name(w.app))});
    }
}

void Desktop::draw_alerts(Frame& s) {
    auto& uf = *f_->ui;
    auto& sf = *f_->small;
    auto& bf = *f_->bold;
    const bool text = uf.ok();
    const core::Rect a = desktop_area();
    const std::uint32_t m = std::max(8u, H_ / 100);
    const std::uint32_t lh = text ? sf.line_height() : 12;
    const std::uint32_t bh = std::max(26u, H_ / 32);
    const std::uint32_t row_h = std::max(bh, 2 * lh + m / 2);
    const std::size_t shown = std::min<std::size_t>(alerts_.size(), 8);
    const std::uint32_t pw = std::min(W_ - 2 * m, std::max(360u, W_ / 3));
    const std::uint32_t ph = 3 * m + bh + std::uint32_t(std::max<std::size_t>(shown, 1)) * (row_h + m / 2);
    const std::uint32_t px = W_ - pw - m, py = a.h > ph + m ? a.h - ph - m / 2 : 0;
    const core::Rect panel{px, py, pw, ph};
    gfx::fill_rect_bgra(s, panel, Colour{24, 27, 36, 255});
    frame_rect(s, panel, 1, kBarLine);
    hot_.push_back({panel, -3, Act::Tray, 999, "alerts.panel"}); // clicks inside keep it open
    std::uint32_t y = py + m;
    if (text)
        bf.draw(s, std::int32_t(px + m), std::int32_t(y + (bh + bf.ascender()) / 2 - 1), "Alerts", kText);
    if (!alerts_.empty()) {
        const std::string clear = "Clear all";
        const std::uint32_t cw = (text ? uf.measure(clear) : 70) + 2 * m;
        const core::Rect cb{px + pw - cw - m, y, cw, bh};
        gfx::fill_rect_bgra(s, cb, inside(cb, px_, py_) ? kBtnHover : kBtn);
        if (text)
            uf.draw(s, std::int32_t(cb.x + m), std::int32_t(cb.y + (bh + uf.ascender()) / 2 - 1), clear, kText);
        hot_.push_back({cb, -3, Act::Tray, 1, "alerts.clear"});
    }
    y += bh + m;
    if (alerts_.empty() && text)
        sf.draw(s, std::int32_t(px + m), std::int32_t(y + sf.ascender()), "Nothing needs you.", kFaint);
    // Newest first.
    for (std::size_t k = 0; k < shown; ++k) {
        const std::size_t i = alerts_.size() - 1 - k;
        const Alert& al = alerts_[i];
        const Colour c = al.level == "error" ? kRed : al.level == "warning" ? kAccent : kDim;
        gfx::fill_rect_bgra(s, {px + m, y, 4, row_h}, c);
        const std::uint32_t xw = bh;
        const core::Rect xb{px + pw - m - xw, y + (row_h - bh) / 2, xw, bh};
        gfx::fill_rect_bgra(s, xb, inside(xb, px_, py_) ? kBtnHover : kBtn);
        if (text) {
            uf.draw(s, std::int32_t(xb.x + (xw - uf.measure("x")) / 2), std::int32_t(xb.y + (bh + uf.ascender()) / 2 - 1),
                    "x", kText);
            const std::time_t t = std::time_t(al.at_ms / 1000);
            std::tm tm{};
            localtime_r(&t, &tm);
            const std::string when = clock_text(tm, set_.clock_24h, false);
            std::string line = al.text;
            const std::uint32_t room = pw > 4 * m + xw + 4 ? pw - 4 * m - xw - 4 : 0;
            while (!line.empty() && uf.measure(line) > room) {
                line.pop_back();
                while (!line.empty() && (static_cast<unsigned char>(line.back()) & 0xC0) == 0x80)
                    line.pop_back();
                if (!line.empty() && (static_cast<unsigned char>(line.back()) & 0xC0) == 0xC0)
                    line.pop_back();
            }
            uf.draw(s, std::int32_t(px + 2 * m), std::int32_t(y + uf.ascender()), line, kText);
            sf.draw(s, std::int32_t(px + 2 * m), std::int32_t(y + row_h - lh + sf.ascender()),
                    when + "  " + al.from, kDim);
        }
        hot_.push_back({xb, -3, Act::Tray, 100 + std::uint32_t(i), "alerts.dismiss." + std::to_string(k)});
        y += row_h + m / 2;
    }
}

void Desktop::draw_launcher(Frame& s) {
    auto& uf = *f_->ui;
    auto& sf = *f_->small;
    auto& bf = *f_->bold;
    const bool text = uf.ok();
    const core::Rect a = desktop_area();
    const std::uint32_t m = std::max(8u, H_ / 100);
    const std::uint32_t lw = std::min(W_, std::max(340u, W_ * 22 / 100));
    std::uint32_t ih = std::max(34u, H_ / 22);
    std::uint32_t gh = text ? sf.line_height() + m : 16;
    const std::uint32_t sh = std::max(28u, H_ / 30);
    const auto items = launcher_items();

    // Height: title, search, then the groups (or the results). When every
    // app does not fit, the rows get shorter, down to two lines of text.
    std::uint32_t nheads = 0, rows = 0;
    if (search_.empty()) {
        for (const Group& g : groups()) {
            ++nheads;
            rows += std::uint32_t(g.apps.size());
        }
    } else {
        nheads = 1;
        rows = std::max<std::uint32_t>(1, std::uint32_t(items.size()));
    }
    const std::uint32_t title_h = (text ? bf.line_height() : 16) + m;
    const std::uint32_t foot = (text ? sf.line_height() : 12) + m;
    const std::uint32_t min_ih = text ? uf.line_height() + sf.line_height() + 2 : 24;
    auto fixed_for = [&] { return m + title_h + sh + m + nheads * gh + foot + m + m / 2; };
    if (a.h > fixed_for() && rows * min_ih > a.h - fixed_for() && text)
        gh = sf.line_height() + 3; // tight: closer group headings
    const std::uint32_t fixed = fixed_for();
    if (a.h > fixed && rows * ih > a.h - fixed)
        ih = std::max(min_ih, (a.h - fixed) / rows);
    const std::uint32_t lh = std::min(a.h, fixed - m / 2 + rows * ih);
    const core::Rect box{std::min(m / 2, W_ - lw), a.h > lh + m / 2 ? a.h - lh - m / 2 : 0, lw, lh};
    darken(s, {box.x + 6, box.y + 6, box.w, box.h}, 90);
    gfx::fill_rect_bgra(s, box, {24, 27, 36, 255});
    frame_rect(s, box, 1, kBorderOn);
    gfx::fill_rect_bgra(s, {box.x, box.y, box.w, 3}, kAccent);
    hot_.push_back({box, -2, Act::Field, 99, "launcher"}); // clicks inside never fall through

    std::uint32_t y = box.y + m;
    if (const gfx::Image* logo = Brand::get().logo(std::max(8u, bf.line_height() * 9 / 10)))
        gfx::draw_image(s, *logo, std::int32_t(box.x + m), std::int32_t(y));
    else if (text)
        bf.draw(s, std::int32_t(box.x + m), std::int32_t(y + bf.ascender()), "PLAY PLAY", kAccent);
    y += title_h;
    // Search box: typing goes here while the launcher is open.
    const core::Rect sr{box.x + m, y, box.w - 2 * m, sh};
    gfx::fill_rect_bgra(s, sr, kField);
    frame_rect(s, sr, 2, kAccent);
    if (text) {
        const std::int32_t base = std::int32_t(sr.y + (sr.h + uf.ascender()) / 2 - 1);
        std::int32_t end = std::int32_t(sr.x + m);
        if (search_.empty())
            uf.draw(s, end, base, "Type to search", kFaint);
        else
            end = uf.draw(s, end, base, search_, kText);
        if (!search_.empty() && (frame_ / 15) % 2 == 0)
            gfx::fill_rect_bgra(s, {std::uint32_t(end + 1), sr.y + sr.h / 5, 2, sr.h * 3 / 5}, kAccent);
    }
    y += sh + m;

    std::size_t idx = 0;
    auto item = [&](App app) {
        const core::Rect r{box.x + 2, y, box.w - 4, ih};
        const bool sel = idx == sel_;
        const bool hov = inside(r, px_, py_);
        if (sel || hov)
            gfx::fill_rect_bgra(s, r, sel ? Colour{52, 58, 76, 255} : Colour{38, 42, 55, 255});
        if (sel)
            gfx::fill_rect_bgra(s, {r.x, r.y, 3, r.h}, kAccent);
        const std::uint32_t is = ih * 6 / 10, iy = r.y + (ih - is) / 2;
        draw_app_icon(s, app, r.x + m, iy, is, *f_->icon);
        if (text) {
            const std::uint32_t tx = r.x + m + is + m;
            const std::uint32_t two = uf.line_height() + sf.line_height();
            const std::uint32_t top = r.y + (ih > two ? (ih - two) / 2 : 0);
            const std::uint32_t tw = r.x + r.w > tx + m ? r.x + r.w - tx - m : 0;
            uf.draw(s, std::int32_t(tx), std::int32_t(top + uf.ascender()), app_name(app), kText);
            sf.draw(s, std::int32_t(tx), std::int32_t(top + uf.line_height() + sf.ascender()),
                    fit_text(sf, app_blurb(app), tw), kDim);
            if (find_win(app))
                sf.draw(s, std::int32_t(r.x + r.w - m - sf.measure("open")), std::int32_t(top + uf.ascender()), "open",
                        kGreen);
        }
        hot_.push_back({r, -2, Act::Launch, std::uint32_t(app), "launch." + lower(app_name(app))});
        y += ih;
        ++idx;
    };
    auto heading = [&](const char* g) {
        if (text)
            sf.draw(s, std::int32_t(box.x + m), std::int32_t(y + (gh - sf.line_height()) / 2 + sf.ascender()), g, kFaint);
        y += gh;
    };
    if (search_.empty()) {
        for (const Group& g : groups()) {
            heading(g.name);
            for (App app : g.apps)
                item(app);
        }
    } else {
        heading("RESULTS");
        for (App app : items)
            item(app);
        if (items.empty() && text)
            uf.draw(s, std::int32_t(box.x + m), std::int32_t(y + (ih + uf.ascender()) / 2), "Nothing matches", kDim);
    }
    if (text) {
        const std::int32_t foot_y = std::int32_t(box.y + box.h - m - sf.line_height());
        sf.draw(s, std::int32_t(box.x + m), foot_y + std::int32_t(sf.ascender()), "Enter opens   Esc closes   F1 toggles",
                kFaint);
        // The Plasma desktop, where it is installed: GIMP, VLC, Windows shares.
        if (plasma.available) {
            const char* label = plasma.starting ? "Desktop starting" : "Plasma desktop";
            const std::uint32_t bw = sf.measure(label) + m;
            const core::Rect r{box.x + box.w - m - bw, std::uint32_t(foot_y) - 2, bw, sf.line_height() + 4};
            const bool hov = inside(r, px_, py_);
            gfx::fill_rect_bgra(s, r, hov ? kBtnHover : Colour{38, 42, 55, 255});
            sf.draw(s, std::int32_t(r.x + m / 2), foot_y + std::int32_t(sf.ascender()), label, hov ? kText : kDim);
            hot_.push_back({r, -2, Act::Plasma, 0, "launcher.plasma"});
        }
    }
}

void Desktop::draw_pointer(Frame& s) {
    // The classic arrow: X outline, . fill.
    static const char* const arrow[] = {
        "X",          "XX",          "X.X",         "X..X",       "X...X",     "X....X",   "X.....X",
        "X......X",   "X.......X",   "X........X",  "X.....XXXXX", "X..X..X",  "X.X X..X", "XX  X..X",
        "X    X..X",  "     X..X",   "      X..X",  "      X..X",  "       XX",
    };
    const std::uint32_t k = H_ >= 1400 ? 2 : 1;
    for (std::uint32_t r = 0; r < sizeof arrow / sizeof arrow[0]; ++r)
        for (std::uint32_t c = 0; arrow[r][c]; ++c) {
            const char ch = arrow[r][c];
            if (ch == ' ')
                continue;
            const std::uint32_t x = std::uint32_t(px_) + c * k, y = std::uint32_t(py_) + r * k;
            gfx::fill_rect_bgra(s, {x, y, k, k}, ch == 'X' ? Colour{0, 0, 0, 255} : Colour{255, 255, 255, 255});
        }
}

// --- right-click menus ---------------------------------------------------------------------

void Desktop::pointer_secondary(bool down) {
    if (!down)
        return;
    if (launcher_) {
        launcher_ = false;
        search_.clear();
    }
    alerts_open_ = false;
    build_menu(px_, py_);
}

void Desktop::run_menu(std::size_t i) {
    if (!menu_ || i >= menu_->items.size())
        return;
    auto run = std::move(menu_->items[i].run);
    menu_->open = false;
    if (run)
        run();
}

std::vector<std::string> Desktop::menu_entries() const {
    std::vector<std::string> v;
    if (menu_ && menu_->open)
        for (const auto& it : menu_->items)
            v.push_back(it.label);
    return v;
}

bool Desktop::menu_choose(const std::string& label) {
    if (!menu_ || !menu_->open)
        return false;
    for (std::size_t i = 0; i < menu_->items.size(); ++i)
        if (menu_->items[i].label == label) {
            run_menu(i);
            return true;
        }
    return false;
}

void Desktop::build_menu(std::int32_t x, std::int32_t y) {
    if (!menu_)
        menu_ = std::make_unique<Menu>();
    Menu& mu = *menu_;
    mu = Menu{};
    mu.x = x;
    mu.y = y;
    // Everything runs through the command layer as the operator, so it is
    // logged like a click on a button, and a failure becomes an alert.
    auto call = [this](std::string action, json::Value args) {
        return [this, action = std::move(action), args = std::move(args)] {
            const ActionResult r = act_->call(action, args, "operator");
            if (!r.ok)
                alert("warning", r.error, "menu");
        };
    };
    auto obj1 = [](const char* k, json::Value v) {
        json::Value o = json::Value::object();
        o[k] = std::move(v);
        return o;
    };
    auto add = [&](std::string label, std::function<void()> fn, bool gap = false, bool danger = false) {
        mu.items.push_back({std::move(label), std::move(fn), gap, danger});
    };

    const Hot* h = nullptr;
    for (auto it = hot_.rbegin(); it != hot_.rend(); ++it)
        if (it->act != Act::MenuItem && inside(it->r, x, y)) {
            h = &*it;
            break;
        }

    if (h && (h->act == Act::FilesRow || h->act == Act::FilesPick) && h->value < fm_->rows().size()) {
        detail::Files& F = *fm_;
        const detail::FileRow r = F.rows()[h->value];
        mu.title = r.name;
        const bool here = F.place().peer.empty();
        if (r.dir) {
            add("Open", [this, r] { fm_->open(r); files_top_ = 0; });
        } else {
            F.pick_only(r.path);
            const bool media = r.kind == "video" || r.kind == "audio" || r.kind == "image";
            if (here && (media || r.kind == "project")) {
                add("Open in Star Edit", [this, call, obj1, r] {
                    call("edit.open", obj1("path", json::Value(r.path)))();
                    open(App::StarEdit);
                });
            }
            if (here && (r.kind == "video" || r.kind == "audio"))
                add("Make captions (Whisper)", call("render.captions", obj1("path", json::Value(r.path))), true);
            if (here && media) {
                bool first = !(r.kind == "video" || r.kind == "audio");
                for (const auto& p : edit::render::presets()) {
                    if (r.kind == "audio" && p.audio.empty())
                        continue;
                    if (r.kind == "image" && p.video.empty())
                        continue;
                    json::Value a = json::Value::object();
                    a["path"] = r.path;
                    a["preset"] = p.name;
                    add("Render as " + p.label, call("render.file", std::move(a)), first);
                    first = false;
                }
            }
            if (media) {
                bool first = true;
                for (const char* cat : {"program", "promo", "ad"}) {
                    add(std::string("Add to the library as ") + (std::string(cat) == "ad" ? "an ad" : std::string("a ") + cat),
                        [this, call, obj1, r, cat] {
                            fm_->pick_only(r.path);
                            call("files.ingest", obj1("category", json::Value(cat)))();
                        },
                        first);
                    first = false;
                }
            }
            bool first = true;
            for (const auto& p : F.places())
                if (p.mesh() && p.name != F.place().name) {
                    add("Send to " + p.name,
                        [this, call, obj1, r, node = p.name] {
                            fm_->pick_only(r.path);
                            call("files.send", obj1("node", json::Value(node)))();
                        },
                        first);
                    first = false;
                }
        }
        if (here)
            add("Move to the trash", call("files.trash", obj1("name", json::Value(r.name))), true, true);
    } else if (h && h->act == Act::EditClip) {
        int t = 0;
        if (se_->editor.project().find(h->value, &t)) {
            se_->selected = h->value;
            se_->track = t;
        }
        mu.title = "Clip";
        auto edit_do = [&](const char* w) { return call("edit.do", obj1("what", json::Value(w))); };
        add("Split at the playhead", edit_do("split"));
        add("Fade in", edit_do("fade_in"), true);
        add("Fade out", edit_do("fade_out"));
        add("Dissolve", edit_do("dissolve"));
        add("Marker here", edit_do("marker"), true);
        add("Delete", edit_do("delete"), true, true);
        add("Delete and close the gap", edit_do("ripple_delete"), false, true);
    } else if (h && h->act == Act::EditMedia) {
        se_->picked_media = h->value;
        mu.title = "Media";
        add("Add to the timeline at the playhead", call("edit.do", obj1("what", json::Value("add_picked_media"))));
        if (h->value < se_->editor.project().media.size()) {
            const edit::Media& md = se_->editor.project().media[h->value];
            if (md.kind != edit::MediaKind::Image)
                add("Make captions (Whisper)", call("edit.captions", obj1("media", json::Value(md.id))), true);
        }
    } else if (h && (h->act == Act::PreviewSrc || h->act == Act::ProgramSrc)) {
        const std::uint32_t src = h->value;
        mu.title = "Source " + std::to_string(src + 1);
        add("Put on preview", [this, src] { out_.push_back({Op::Preview, src, {}, {}}); });
        add("Take to air (cut)", [this, src] {
            out_.push_back({Op::Preview, src, {}, {}});
            out_.push_back({Op::Cut, 0, {}, {}});
        }, false, true);
    } else if (h && (h->act == Act::Task || h->act == Act::Launch) && h->value < kAppCount) {
        const App app = static_cast<App>(h->value);
        mu.title = app_name(app);
        const Win* w = find_win(app);
        if (!w || w->minimized)
            add("Open", [this, app] { open(app); });
        else
            add("Minimize", [this, app] { minimize(app); });
        if (w)
            add("Close", [this, app] { close(app); }, true);
    } else if (Win* w = top_at(x, y)) {
        const App app = w->app;
        raise(*w);
        mu.title = app_name(app);
        add("Minimize", [this, app] { minimize(app); });
        add("Close", [this, app] { close(app); });
    } else if (y < std::int32_t(desktop_area().h)) {
        mu.title = "PlayPlay";
        for (App a : {App::Switcher, App::Multiviewer, App::OnAir, App::Grid, App::StarEdit, App::Files, App::Assistant})
            add(std::string("Open ") + app_name(a), [this, a] { open(a); });
        if (plasma.available)
            add("Plasma desktop", [this] { request_plasma(); }, true);
        add("Settings", [this] { open(App::Settings); }, !plasma.available);
    }
    mu.open = !mu.items.empty();
}

void Desktop::draw_menu(Frame& s) {
    Menu& mu = *menu_;
    auto& uf = *f_->ui;
    auto& sf = *f_->small;
    const bool text = uf.ok();
    auto clip_text = [&](gfx::TextRenderer& t, std::string str, std::uint32_t room) {
        if (!text)
            return str;
        while (!str.empty() && t.measure(str) > room) {
            str.pop_back();
            while (!str.empty() && (static_cast<unsigned char>(str.back()) & 0xC0) == 0x80)
                str.pop_back();
            if (!str.empty() && (static_cast<unsigned char>(str.back()) & 0xC0) == 0xC0)
                str.pop_back();
        }
        return str;
    };
    const std::uint32_t m = std::max(8u, H_ / 100);
    const std::uint32_t row_h = std::max(24u, H_ / 36);
    const std::uint32_t head_h = mu.title.empty() ? m / 2 : (text ? sf.line_height() : 12) + m;
    std::uint32_t w = std::max(180u, W_ / 9);
    for (const auto& it : mu.items)
        w = std::max(w, (text ? uf.measure(it.label) : std::uint32_t(8 * it.label.size())) + 3 * m);
    w = std::min(w, W_ > 2 * m ? W_ - 2 * m : W_);
    const std::uint32_t h = head_h + std::uint32_t(mu.items.size()) * row_h + m / 2;
    // Below and right of the pointer, moved in where the screen ends.
    std::int64_t bx = mu.x, by = mu.y;
    if (bx + w > W_)
        bx = std::max<std::int64_t>(0, std::int64_t(W_) - std::int64_t(w));
    if (by + h > H_)
        by = std::max<std::int64_t>(0, std::int64_t(H_) - std::int64_t(h));
    mu.box = {std::uint32_t(bx), std::uint32_t(by), w, std::min(h, H_)};
    mu.row_h = row_h;
    mu.head_h = head_h;
    gfx::fill_rect_bgra(s, mu.box, Colour{24, 27, 36, 255});
    frame_rect(s, mu.box, 1, kBarLine);
    if (text && !mu.title.empty())
        sf.draw(s, std::int32_t(mu.box.x + m), std::int32_t(mu.box.y + m / 2 + sf.ascender()),
                clip_text(sf, mu.title, w - 2 * m), kFaint);
    for (std::size_t i = 0; i < mu.items.size(); ++i) {
        const auto& it = mu.items[i];
        const core::Rect r{mu.box.x + 1, mu.box.y + head_h + std::uint32_t(i) * row_h, w - 2, row_h};
        if (r.y + r.h > H_)
            break;
        if (inside(r, px_, py_))
            mu.sel = i;
        hot_.push_back({r, -4, Act::MenuItem, std::uint32_t(i), "menu." + it.label});
        if (i == mu.sel)
            gfx::fill_rect_bgra(s, r, kBtnHover);
        if (it.gap && i > 0)
            gfx::fill_rect_bgra(s, {r.x + m / 2, r.y, r.w > m ? r.w - m : r.w, 1}, kBarLine);
        if (text)
            uf.draw(s, std::int32_t(r.x + m), std::int32_t(r.y + (row_h + uf.ascender()) / 2 - 1),
                    clip_text(uf, it.label, w - 2 * m), it.danger ? kAccent : kText);
    }
}


} // namespace playplay::console
