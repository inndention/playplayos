// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The operator desktop: the console's tools in their own windows, a small
// launcher and a taskbar, all drawn straight onto the screen. Windows can be
// moved, resized, minimised, maximised and closed with the mouse; the console's
// keyboard shortcuts keep working whenever no text box has the keyboard.
//
// The desktop never touches the engine itself: what the operator does comes
// out as Commands (take_commands) for the engine loop to apply.
#pragma once

#include "playplay/console/actions.hpp"
#include "playplay/console/agent.hpp"
#include "playplay/console/console.hpp"
#include "playplay/console/heal.hpp"
#include "playplay/console/mv_build.hpp"
#include "playplay/core/airlink.hpp"
#include "playplay/console/settings.hpp"
#include "playplay/console/tray.hpp"
#include "playplay/edit/project.hpp"
#include "playplay/sched/cache.hpp"
#include "playplay/sched/playout.hpp"
#include "playplay/sched/sched.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace playplay::show {
class ShowAudio;
class Ledger;
class TelemetryPoller;
class CallBridge;
}

namespace playplay::spot {
class Job;
}

namespace playplay::console {

enum class App : std::uint8_t {
    Multiviewer,
    Switcher,
    Graphics,
    BrowserInputs,
    WebPage,
    Health,
    Cast,
    Grid,     ///< the 7 x 24 week grid
    HourLog,  ///< one planned hour, item by item
    Recipes,  ///< hour recipes and their parts
    StarEdit, ///< the non-linear editor and its model harness
    SpotLab,  ///< the spot generator: brief, stages and review
    Files,    ///< the file manager: this box, the mesh, ingest and sends
    Assistant,   ///< talk to a model that drives the console through actions
    Automations, ///< actions or assistant jobs on a timer or an event
    Settings,    ///< model keys, the mesh, the API token, the assistant's permissions, clock
    IO,          ///< cameras, control surfaces, devices and outputs
    CG,          ///< graphics with animations in, out and loops, and the CG channel
    OnAir,       ///< the playout channel: on air now, the rundown, the library and the as-run
};
inline constexpr std::size_t kAppCount = 19;

class IoHub;
class AudioHub;
class NetHub;
class Playout;
class CameraSource;
class ModelStore;
class LinkBook;
class LinkClient;
class LinkJobs;
class LinkServer;
class PwBusOut;
struct VideoDevice;

namespace detail {
class StarEdit;
class SpotLab;
class Files;
class CgEdit;
class RenderQueue;
struct SceneJobs;
}

/// The app's name as the launcher and taskbar show it.
const char* app_name(App a) noexcept;

struct DesktopConfig {
    std::string screen;          ///< shown in System health, e.g. "/dev/dri/card0 1920x1080@60"
    bool web = true;             ///< the web page window can start its own browser
    std::string browser_backend = "wpe";
    std::string browser_host;    ///< empty = the installed browser host
    /// The schedule file (the text form in sched.hpp). Empty: the demo
    /// schedule, which can be changed but not saved. A path that doesn't
    /// exist yet starts from the demo and saves there.
    std::string schedule_path;
    /// The day the grid opens on; unset = today on the station clock.
    std::optional<sched::Date> today;
    /// The project Star Edit opens (a .starproj); empty = a new one that
    /// saves under ~/StarEdit.
    std::string edit_project;
    /// The model keys file; empty = ~/.config/playplay/ai-keys.
    std::string ai_key_file;
    /// Where Spot Lab keeps its spots, one folder each; empty =
    /// ~/PlayPlay/Spots.
    std::string spot_folder;
    /// The file manager's home and media folders; empty = $HOME and
    /// $HOME/Media. Ingest copies into the media folder.
    std::string files_home;
    std::string media_folder;
    /// The mesh service's config (for the token, the bridge and the named
    /// nodes); empty = /var/lib/playplay/mesh.conf.
    std::string mesh_config;
    /// The studio fabric master's registry (host/pp_fabric.py); empty =
    /// $PLAYPLAY_STUDIO_REGISTRY or ~/.local/state/playplay-studio/registry.json.
    std::string studio_registry;
    /// The CG editor's graphics library; empty = <state_dir>/graphics, or
    /// ~/PlayPlay/Graphics without a state folder.
    std::string graphics_folder;
    /// Where renders go; empty = the media folder's Renders folder.
    std::string render_folder;
    /// Where the sound cards are listed (tests use a folder of their own).
    std::string asound_root = "/proc/asound";
    /// Where the console keeps its settings, automations and API token; empty
    /// = nothing is saved (tests and snapshots).
    std::string state_dir;
    /// Where copies of files about to air are kept (the media cache); empty =
    /// <state_dir>/media-cache, or no cache without a state folder; "off" =
    /// no cache.
    std::string media_cache;
    /// The show's stem archive; empty = /srv/nhtv/archive when there is one,
    /// else <state_dir>/nhtv/archive.
    std::string show_archive;
    /// Where the station ledger reads temperatures and load: empty = /sys and
    /// /proc; "off" = it doesn't; otherwise a folder holding sys/ and proc/.
    std::string show_sensors;
    /// The call-in bridge's settings file: empty = <state_dir>/callin.conf;
    /// "off" = no calls. With no file the bridge doesn't listen.
    std::string callin_conf;
    /// The pw-cat that sends the show's buses to PipeWire; empty = the one on
    /// PATH; "off" = none.
    std::string pw_cat;
};

/// Something the operator should know about, shown in the tray.
struct Alert {
    std::int64_t at_ms = 0;
    std::string level; ///< info, warning or error
    std::string text;
    std::string from;  ///< who raised it
};

/// One key from the keyboard, with the modifiers held at the time.
struct KeyPress {
    int code = 0;        ///< Linux key code
    bool shift = false, ctrl = false, alt = false;
    bool repeat = false; ///< held down (auto-repeat)
};

/// What a window looks like from outside, for the taskbar and tests.
struct WindowInfo {
    App app;
    core::Rect frame;    ///< the whole window, title bar included
    bool minimized = false, maximized = false, focused = false;
};

class Desktop {
  public:
    explicit Desktop(DesktopConfig cfg = {});
    ~Desktop();
    Desktop(const Desktop&) = delete;
    Desktop& operator=(const Desktop&) = delete;

    /// Draw everything: windows, taskbar, launcher and the pointer.
    void draw(Frame& screen, const Switcher& sw, const State& st);
    /// A multiviewer layout's picture for outputs routed to multiview:<slot>
    /// (engine thread, once a frame); null when there is no such layout.
    const core::FrameRef* multiview_frame(std::uint32_t slot, const Switcher& sw, std::int64_t frame_index);

    // Input. Positions are screen pixels.
    void pointer_move(std::int32_t x, std::int32_t y);
    void pointer_button(bool down);
    /// The right button: a menu of what can be done to the thing under the
    /// pointer. A left click on an entry runs it; anywhere else, or Esc,
    /// closes the menu.
    void pointer_secondary(bool down);
    void key(const KeyPress& k);
    /// The open menu's entries ("" for none open), for tests and the
    /// assistant's view of the screen.
    std::vector<std::string> menu_entries() const;
    /// Runs the open menu's entry with this label; false if there is none.
    bool menu_choose(const std::string& label);

    /// What the operator asked the engine to do since the last call.
    std::vector<Command> take_commands();

    // Windows and launcher.
    void open(App a);                   ///< open (or bring up) the app's window
    void close(App a);
    void minimize(App a);
    void toggle_launcher();
    bool launcher_open() const noexcept { return launcher_; }
    void set_search(const std::string& s);
    /// Apps the launcher shows for the current search, in order.
    std::vector<App> launcher_items() const;
    std::vector<WindowInfo> windows() const; ///< bottom to top
    std::optional<App> focused() const;

    /// Where a labelled button or text box was drawn last frame (tests and
    /// scripted snapshots click through this).
    std::optional<core::Rect> find(const std::string& label) const;
    /// The pointer position.
    std::int32_t pointer_x() const noexcept { return px_; }
    std::int32_t pointer_y() const noexcept { return py_; }
    bool show_pointer = true;
    DesktopConfig& config() noexcept { return cfg_; }

    /// The schedule the grid, hour log and recipes windows edit.
    const sched::Schedule& schedule() const;
    /// The week the grid shows (its Monday) and the hour picked in it.
    sched::Date grid_monday() const;
    void select_hour(int weekday, int hour);
    /// Writes the schedule file. False (and why) if there is none or it fails.
    bool save_schedule(std::string* error = nullptr);

    /// Star Edit's project, playhead (microseconds) and last message.
    edit::Editor& star_editor();
    std::int64_t star_playhead() const;
    void star_seek(std::int64_t us);
    const std::string& star_status() const;

    /// Spot Lab's spot and last message. spot_wait() waits for a stage run
    /// to finish (tests and scripted snapshots).
    const spot::Job& spot_job() const;
    const std::string& spot_status() const;
    void spot_wait();

    /// The file manager: open a folder on this box, the names it shows (in
    /// order), its last message, and a wait for listings and copies to
    /// finish (tests and scripted snapshots).
    void files_go(const std::string& path);
    std::vector<std::string> files_names() const;
    const std::string& files_status() const;
    const std::string& files_media() const;
    void files_wait();
    /// Waits for the render queue to empty (tests and scripted snapshots).
    void render_wait();
    /// Waits until no scene job (scene.look, scene.audio, scene.render) is running, then tells (tests).
    void scene_wait();

    /// The command layer: every function above is also an action (see
    /// actions.hpp), for the HTTP API, MCP, the assistant and automations.
    Actions& actions() noexcept { return *act_; }
    Assistant& assistant() noexcept { return *ai_; }
    /// A conversation by name: "desk" (or "") is the Assistant window's,
    /// others are the command line's (pp chat). `make` starts one if there
    /// is room (8 at most; idle ones go after 30 minutes). Null otherwise.
    Assistant* chat(const std::string& session, bool make = false);
    /// What a chat card shows now: the card as the assistant made it, with
    /// its live parts filled in (the hour's items, transfer progress, what
    /// is on air). The window and the command line both draw from this.
    json::Value widget_live(const json::Value& widget);
    /// Runs an action as the operator and puts what it did in the Assistant
    /// window's chat, with its card if it has one (the --call option).
    ActionResult call_to_chat(const std::string& action, const json::Value& args);
    Automations& automations() noexcept { return *auto_; }
    ConsoleSettings& settings() noexcept { return set_; }
    /// Once a frame on the console thread, before draw(): keeps the last
    /// state for actions, runs queued calls, the assistant and automations.
    void tick(const State& st);
    const State& last_state() const noexcept { return st_; }
    void alert(const std::string& level, const std::string& text, const std::string& from = "console");
    /// Self-healing: the console program's healer and its air link with the
    /// standby engine (either may be null). Applies the saved settings.
    void attach_heal(Healer* h, core::AirLink* link);
    /// The aircheck (needs attach_io): starts it with the saved settings.
    void start_aircheck();
    const std::vector<Alert>& alerts() const noexcept { return alerts_; }
    void clear_alerts();
    void dismiss_alert(std::size_t i); ///< i counts from the oldest
    bool alerts_open() const noexcept { return alerts_open_; }
    /// The tray's meters: percent busy, or -1 when unknown.
    int cpu_load() const noexcept;
    int gpu_load() const noexcept;
    int mem_load() const noexcept;
    /// Called with the new token when the operator makes a new API token in
    /// Settings (main hands it to the web server).
    std::function<void(const std::string&)> on_new_api_token;
    /// The remote desktop as the console program runs it (shown in Settings).
    struct RemoteView {
        bool running = false;
        int viewers = 0;
        std::vector<std::string> addresses;
        std::string error;
    };
    RemoteView remote_view;
    /// How the CPUs are shared out (shown in System health), set by main.
    std::string cpu_plan_line;
    /// The Plasma desktop beside the console, as main sees it.
    struct PlasmaView {
        bool available = false; ///< installed on this machine
        bool starting = false;  ///< asked for, not showing yet
        bool showing = false;   ///< it has the screen now
    };
    PlasmaView plasma;
    /// Ask for the Plasma desktop (the launcher's button, the screen.desktop
    /// action). The console keeps running; main hands the screen over.
    void request_plasma() noexcept { plasma_wanted_ = plasma.available; }
    bool take_plasma_request() noexcept {
        const bool w = plasma_wanted_;
        plasma_wanted_ = false;
        return w;
    }
    /// Where the remote desktop's password hash is kept ("" without a state
    /// folder: then there is no remote desktop).
    std::string remote_password_file() const;
    /// The model key file the assistant, Star Edit and Spot Lab share.
    std::string key_file() const;
    /// The I/O hub (cameras, control surfaces, outputs). Without one the
    /// I/O window and the io.* actions say it isn't running.
    void attach_io(IoHub* io) noexcept { io_ = io; }
    IoHub* io() noexcept { return io_; }
    /// Network cameras, discovery and PTZ (needs attach_io too).
    void attach_net(NetHub* net) noexcept { net_ = net; }
    /// Sound cards and microphones; attach before attach_playout so the
    /// playout's sound goes where program sound goes.
    void attach_audio(AudioHub* audio) noexcept { audio_ = audio; }
    AudioHub* audio() noexcept { return audio_; }
    /// Starts the playout channel feeding the switcher's PLAYOUT source.
    /// Without it the On Air window and the playout.* actions say it isn't
    /// running.
    void attach_playout(CameraSource* source, const core::FrameDesc& video);
    Playout* playout() noexcept { return po_.get(); }

  private:
    struct Win;
    struct Hot;
    struct Fonts;
    struct Web;
    struct Sched;

    Win* find_win(App a);
    const Win* find_win(App a) const;
    Win* top_at(std::int32_t x, std::int32_t y);
    void raise(Win& w);
    void place_default(Win& w);
    void clamp(Win& w);
    core::Rect desktop_area() const;
    core::Rect title_bar(const Win& w) const;
    core::Rect client(const Win& w) const;
    void launch_selected();
    void click_hot(const Hot& h);
    void type_into(std::string& field, const KeyPress& k);
    void submit_field(int field);
    void layout_defaults();
    void spot_fields(); ///< fill Spot Lab's text boxes from its brief
    void spot_brief();  ///< and its brief from the text boxes
    void register_actions();        ///< desktop_actions.cpp
    void submit_automation();       ///< the Automations window's form
    void settings_click(std::uint32_t what); ///< the Settings window's buttons
    void save_model_keys();
    void save_mesh();
    void save_remote_password();
    void save_share_password();
    void set_share(bool on);
    std::string share_dir() const; ///< "" when this box has no Windows file sharing
    void save_settings();
    std::string mesh_conf() const;
    std::string mesh_state() const;   ///< the mesh service's state file
    bool join_mesh();                 ///< a pasted join code into the mesh config
    void mesh_sync_now(std::string* note = nullptr); ///< asks the mesh service to run every sync rule
    void add_nearby(std::size_t i);   ///< a nearby box into the mesh config as a node
    void refresh_settings_view();
    void watch_load(std::int64_t now_ms); ///< the meters and the CPU and disk alerts
    void register_io_actions();            ///< desktop_io.cpp
    void io_tick();                        ///< run fired bindings, take the hub's alerts
    void io_click(std::uint32_t what);     ///< the I/O window's buttons
    /// What outputs can carry: (source, label) for program, preview and each switcher input.
    std::vector<std::pair<std::string, std::string>> route_sources() const;
    std::string route_label(const std::string& source) const;
    /// io.route as the operator; "" when done, or why not.
    std::string act_route(const std::string& output, const std::string& source);
    /// An io.audio_* action as the operator; "" when done, or why not.
    std::string act_audio(const std::string& action, const json::Value& args);
    /// Points the playout's sound at the program sound card again.
    void playout_follow_audio();
    void refresh_io_view();
    /// Checks and adds a binding (the window and io.bind). Empty when done.
    std::string io_bind(const std::string& trigger, const std::string& action, const std::string& args,
                        const std::string& label);
    void draw_alerts(Frame& s);
    void register_cg_actions();            ///< desktop_cg.cpp
    void cg_click(std::uint32_t what);     ///< the CG editor's buttons
    void cg_submit(int field);
    void cg_fields();                      ///< the text boxes from the graphic and its picked element
    void register_agent_actions();         ///< desktop_agent.cpp: agent.* and ui.show
    void register_render_actions();        ///< desktop_render.cpp: render.*
    void register_heal_actions();          ///< desktop_heal.cpp: heal.*
    void heal_tick();                      ///< desktop_heal.cpp: alerts from the healer
    std::string heal_summary() const;      ///< desktop_heal.cpp: for System health
    std::string standby_summary() const;   ///< desktop_heal.cpp
    void register_aircheck_actions();      ///< desktop_aircheck.cpp: aircheck.*
    void register_plasma_actions();        ///< desktop_plasma.cpp: screen.desktop
    bool plasma_wanted_ = false;
    void register_playout_actions();       ///< desktop_onair.cpp: playout.*
    void onair_click(std::uint32_t what);  ///< desktop_onair.cpp: the On Air window's buttons
    void onair_tick();                     ///< desktop_onair.cpp: hands the schedule over
    std::vector<const sched::Asset*> onair_library() const; ///< what the library column lists
    std::unique_ptr<Playout> po_;
    std::uint64_t po_version_ = ~std::uint64_t(0); ///< the schedule change it last got
    int po_pick_ = -1;                     ///< picked row in the rundown
    std::size_t po_lib_page_ = 0;          ///< library column page
    std::string po_cat_;                   ///< library filter: a category, or all
    void aircheck_tick(std::int64_t now_ms); ///< desktop_aircheck.cpp: its System health line
    void register_cache_actions();         ///< desktop_cache.cpp: cache.*
    void cache_setup();                    ///< desktop_cache.cpp
    void cache_tick(std::int64_t now_ms);  ///< desktop_cache.cpp: what airs soon, alerts
    void render_tick();                    ///< alerts and events for renders that ended
    void register_model_actions();         ///< desktop_render.cpp: models.*
    /// Queues captions for one file with the chosen Whisper model; "" when queued, or why not.
    std::string render_captions(const std::string& path, std::uint64_t* id = nullptr);
    /// Captions for a clip in Star Edit's media bin: queued like render_captions,
    /// and put on the timeline's Captions track, lined up with the clip, when done.
    std::string edit_captions(const std::string& media_id, std::uint64_t* id = nullptr);
    /// Reads a .srt onto the Captions track, lined up with `media_id`'s first
    /// clip on the timeline (at the playhead when it has none, or no media is
    /// named). Returns how many captions went on; `note` says what happened.
    int edit_import_captions(const std::string& srt, const std::string& media_id, std::string* note = nullptr);
    void set_render_scaler(const std::string& name);
    void set_render_retime(const std::string& rate, const std::string& retime);
    std::string render_folder() const;
    std::vector<std::string> render_script_dirs() const;
    /// A VapourSynth script in the console's script folders, by name; "" if none.
    std::string render_script(const std::string& name) const;
    /// Queues Star Edit's timeline; "" when queued, or why not.
    std::string render_timeline(const std::string& preset, const std::string& name, std::uint64_t* id = nullptr);
    void setup_chat(Assistant& a);         ///< permissions, cards and notes for a conversation
    /// The card (if any) for an action the assistant ran.
    json::Value widget_for(const std::string& action, const json::Value& args, const json::Value& value);
    /// Draws one chat card at (x, y), `w` wide; returns its height. With
    /// `measure`, only works the height out.
    std::uint32_t draw_widget(Frame& v, const json::Value& live, std::uint32_t x, std::uint32_t y, std::uint32_t w,
                              const Switcher& sw, bool measure, core::Rect at, std::uint64_t line_n);
    void chat_press(std::uint32_t i);      ///< a button on a chat card

    void draw_background(Frame& s);
    void draw_window(Frame& s, Win& w, const Switcher& sw, const State& st);
    void draw_app(Frame& view, Win& w, core::Rect at, const Switcher& sw, const State& st);
    void draw_taskbar(Frame& s, const State& st);
    void draw_launcher(Frame& s);
    void draw_pointer(Frame& s);

    DesktopConfig cfg_;
    std::uint32_t W_ = 0, H_ = 0;
    std::vector<std::unique_ptr<Win>> wins_; // bottom to top
    std::unique_ptr<Multiviewer> mv_;
    std::unique_ptr<Fonts> f_;
    struct Menu;
    std::unique_ptr<Menu> menu_;
    void build_menu(std::int32_t x, std::int32_t y);
    void draw_menu(Frame& s);
    void run_menu(std::size_t i);
    std::unique_ptr<Web> web_;
    std::unique_ptr<Sched> sc_;
    std::unique_ptr<detail::StarEdit> se_;
    std::unique_ptr<detail::SpotLab> sl_;
    std::unique_ptr<detail::Files> fm_;
    std::unique_ptr<detail::CgEdit> cg_;
    std::unique_ptr<detail::RenderQueue> rq_;
    std::unique_ptr<ModelStore> models_;   ///< Whisper and Kokoro downloads
    std::size_t model_pick_ = 0;           ///< the model Settings' picker shows
    std::map<std::uint64_t, std::string> caption_jobs_; ///< render job -> Star Edit media id
    Healer* heal_ = nullptr;                     // null: no self-healing (snapshots)
    core::AirLink* air_ = nullptr;               // null: no standby engine link
    std::string aircheck_line_ = "off";          // System health, refreshed every 5 s
    // The studio fabric (desktop_studio.cpp): the master's live count.
    json::Value studio_;
    std::string studio_line_, studio_can_;
    double studio_seen_at_ = -1;  // newest event already told
    std::int64_t next_studio_ms_ = 0;
    void studio_tick(std::int64_t now_ms);
    void register_studio_actions();
    // Scene tools (desktop_scene.cpp): looks, sound and renders by anim/scene, and the review timeline.
    std::shared_ptr<detail::SceneJobs> scene_;
    void scene_tick();
    void register_scene_actions();
    std::vector<std::pair<std::string, std::string>> studio_rows() const;
    std::int64_t next_aircheck_ms_ = 0;
    std::unique_ptr<sched::MediaCache> cache_;   // null: no cache
    std::int64_t next_cache_ms_ = 0, next_cache_report_ms_ = 0;
    std::uint64_t cache_version_ = 0;            // the schedule change it last saw
    std::set<std::string> cache_alerted_;        // assets already in an alert
    sched::CacheReport cache_report_;            // the last one, for drawing
    std::string files_cat_ = "program"; // what ingest files things as
    std::size_t files_node_ = 0;        // which node Send goes to
    std::size_t files_top_ = 0;         // first row shown
    void files_take();                  // finished ingests into the library
    // Where the Star Edit timeline was drawn (screen pixels), for dragging.
    std::int32_t edit_x0_ = 0;          ///< x of view_start
    std::uint32_t edit_width_ = 0;
    core::Rect edit_lanes_{};
    std::uint32_t edit_lane_h_ = 1;
    std::uint64_t drag_clip_ = 0;
    std::vector<Hot> hot_;     // last frame's clickable places
    std::vector<Command> out_;
    std::vector<std::byte> bg_; // cached wallpaper
    std::uint32_t bg_w_ = 0, bg_h_ = 0;

    bool launcher_ = false;
    std::string search_;
    std::size_t sel_ = 0;

    std::int32_t px_ = 0, py_ = 0;
    bool down_ = false;
    enum class Drag : std::uint8_t { None, Move, Resize, Clip, Scrub } drag_ = Drag::None;
    std::int32_t grab_x_ = 0, grab_y_ = 0;
    core::Rect grab_rect_{};
    std::int64_t last_click_ns_ = 0;
    std::int32_t last_click_x_ = -100, last_click_y_ = -100;

    // Text boxes: which one has the keyboard (-1 = none) and their text.
    int focus_field_ = -1;
    static constexpr std::size_t kFields = 56;
    std::array<std::string, kFields> fields_;
    std::array<bool, kFields> edited_{}; // typed into since last sent
    std::int64_t frame_ = 0;
    std::vector<std::string> cast_ids_; // the Cast window's rows, last frame

    std::unique_ptr<Actions> act_;
    std::unique_ptr<Assistant> ai_;
    std::map<std::string, std::unique_ptr<Assistant>> chats_; ///< the command line's conversations
    ModelCall model_;                    ///< how a conversation reaches the model
    struct ChatButton {
        std::string action;
        json::Value args;
        std::string label;
    };
    std::vector<ChatButton> chat_btns_;  ///< the chat cards' buttons, last frame
    struct ChatPic;                      ///< a graphic card's picture, kept between frames
    std::map<std::uint64_t, std::shared_ptr<ChatPic>> chat_pics_;
    std::unique_ptr<Automations> auto_;
    ConsoleSettings set_;
    State st_;
    std::vector<Alert> alerts_;
    std::optional<bool> want_l3_, want_crawl_; // toggles sent, not yet seen in the state
    std::int64_t clock_min_ = -1;
    std::size_t ai_top_ = 0;   // assistant lines scrolled back
    std::string auto_status_ = "Name it, say when, and say what to do";
    struct AiRoute;                      // the model route, shared with model calls
    std::shared_ptr<AiRoute> ai_route_;
    struct SetView;                      // what the Settings window shows
    std::unique_ptr<SetView> sv_;
    IoHub* io_ = nullptr;
    AudioHub* audio_ = nullptr;
    struct IoView;                       // what the I/O window shows
    std::unique_ptr<IoView> iv_;
    std::uint32_t io_tab_ = 0;           // cameras, devices, controls, outputs, network, routing, sound
    std::size_t io_kind_ = 0;            // the new output's kind
    std::string io_status_;
    NetHub* net_ = nullptr;
    std::uint64_t net_gen_ = 0;          // the network cameras last given to the I/O hub
    std::map<std::string, std::string> net_nodes_; // and their addresses
    std::size_t io_ptz_cam_ = 0;         // the camera source the PTZ pad drives
    bool io_ptz_save_ = false;           // the preset buttons save instead of recall
    std::size_t io_ptz_kind_ = 0;        // the new network camera's PTZ kind
    /// The camera device on camera source `slot` (index), for PTZ.
    std::optional<VideoDevice> io_cam_device(std::size_t slot) const;
    std::string io_ptz(std::size_t slot, int what, double a = 0, double b = 0, double c = 0, int ms = 0);
    std::unique_ptr<LoadMeter> load_;
    // Linked boxes (desktop_links.cpp). Declared after act_: they go first.
    std::unique_ptr<LinkBook> link_book_;
    std::unique_ptr<LinkClient> link_client_;
    std::unique_ptr<LinkJobs> link_jobs_;
    std::unique_ptr<LinkServer> link_server_;
    bool link_failed_ = false;           // the server couldn't start with these settings
    std::string link_error_;
    std::string link_listening_;         // the address the running server has
    std::uint64_t link_pair_job_ = 0;    // pairing from Settings, in flight
    std::int64_t link_next_ms_ = 0;
    void register_link_actions();        ///< desktop_links.cpp: links.*
    void links_setup();
    void links_tick(std::int64_t now_ms);
    void link_click(std::uint32_t what); ///< Settings' linked-box buttons
    void link_pair_from_fields();
    std::string box_name() const;        ///< the mesh name, or the host name
    // Multiviewer layouts (desktop_mv.cpp). After the links: stills come over them.
    std::unique_ptr<MvBook> mv_book_;
    std::unique_ptr<MvRenderer> mv_win_;
    std::map<std::uint32_t, std::unique_ptr<MvRenderer>> mv_out_; // by slot, for routed outputs
    std::map<std::string, MvStill> mv_stills_;                   // linked boxes' program stills
    std::map<std::uint64_t, std::string> mv_still_jobs_;         // still calls in flight: job -> box
    std::map<std::string, std::int64_t> mv_still_due_;           // when to ask each box again
    std::string mv_shown_;                                       // the window's layout; empty = Standard
    bool mv_edit_ = false;
    std::size_t mv_preset_pick_ = 0;
    std::int64_t mv_next_ms_ = 0;
    const Switcher* sw_seen_ = nullptr; // the switcher last drawn with
    void mv_setup();
    void register_mv_actions();
    void mv_tick(std::int64_t now_ms);
    bool mv_still_done(std::uint64_t job, const ActionResult& r);
    bool mv_draw_window(Frame& v, const Switcher& sw);
    void mv_click(std::uint32_t what, std::size_t inputs);
    std::string mv_new_from_preset(std::size_t inputs, std::string* why);
    std::vector<std::string> mv_sources(std::size_t inputs) const;
    std::vector<std::string> mv_linked_boxes_in_use() const;
    std::vector<std::uint32_t> mv_routed_slots() const;
    // Sharing a channel with linked boxes (desktop_share.cpp).
    std::string share_box_;  // the linked box this channel mirrors; empty: none
    std::string share_note_; // how the mirror is doing, in words
    std::uint64_t share_job_ = 0;
    std::int64_t share_next_ms_ = 0, share_last_ok_ms_ = 0;
    std::map<std::uint64_t, std::pair<std::string, bool>> share_copy_jobs_; // copy calls: job -> box, replace
    std::string share_copy_note_;
    void share_setup();
    void register_share_actions();
    void share_tick(std::int64_t now_ms);
    bool share_done(std::uint64_t job, const ActionResult& r, std::int64_t sent_ms, std::int64_t answered_ms);
    std::string share_start(const std::string& box); ///< "" when it started, else why not
    void share_stop(const std::string& why);
    void share_click();
    json::Value share_json() const;
    sched::RunItem share_item(const json::Value& row, int* missing) const;
    // The show's audio buses (desktop_show.cpp). The output goes before the
    // engine, so the engine (and its live thread) stops first.
    std::unique_ptr<PwBusOut> show_pw_;
    std::unique_ptr<show::ShowAudio> show_;
    std::string show_pw_note_, show_alerted_error_;
    std::uint64_t show_xruns_seen_ = 0;
    bool show_override_ = false; ///< the operator has the show; agents can't change it
    std::string show_override_note_;
    std::int64_t show_override_since_ms_ = 0;
    struct ShowRender;
    std::shared_ptr<ShowRender> show_render_; ///< the batch render running or last run
    bool show_render_told_ = true;
    void show_setup();
    void register_show_actions();
    void show_tick();
    std::string show_live(bool on, bool pipewire); ///< "" when done, else why not
    std::string show_archive() const;
    json::Value show_json() const;
    // The station ledger, karend (docs/nhtv.md, phase 3). The poller is
    // declared after the ledger so it stops first.
    std::unique_ptr<show::Ledger> ledger_;
    std::unique_ptr<show::TelemetryPoller> ledger_poll_;
    std::string ledger_error_;
    std::int64_t ledger_tick_ms_ = 0, ledger_incidents_seen_ = -1;
    void ledger_setup();
    void register_ledger_actions();
    void ledger_tick(std::int64_t now_ms);
    json::Value ledger_json();

    // The call-in bridge (desktop_callin.cpp); after the ledger and the show
    // so it stops first.
    std::unique_ptr<show::CallBridge> callin_;
    std::string callin_note_;
    std::mutex callin_m_; ///< guards everything below (the bridge's threads use it)
    std::map<std::string, std::string> rig_states_;
    std::deque<json::Value> callin_said_;
    std::uint64_t callin_seq_ = 0, callin_clips_ = 0;
    std::int64_t callin_tick_ms_ = 0;
    std::string callin_whisper_, callin_archive_;
    std::string callin_conf_path() const;
    void callin_setup();
    void callin_tick();
    void register_callin_actions();
    json::Value callin_json();
    std::string callin_transcribe(const std::vector<float>& pcm16k);
    std::int64_t next_load_ms_ = 0, next_disk_ms_ = 0;
    int cpu_high_s_ = 0;
    bool cpu_alerted_ = false;
    std::vector<std::string> disk_alerted_;
    bool alerts_open_ = false;
    std::size_t alerts_seen_ = 0; // alerts there were when the list was last opened
};

} // namespace playplay::console
