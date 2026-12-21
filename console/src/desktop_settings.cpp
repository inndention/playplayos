// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The Settings window: model keys, which model ladder the assistant uses,
// what the assistant may do without asking, the clock and alert levels, the
// mesh's name, bridge, hub and token, and the API token. Keys and tokens are
// written to files only this user can read; the window shows only whether
// each is set and its last four characters. None of this is an action: the
// assistant, automations and the API can't read or change these.
#include "desktop_parts.hpp"

#include <sys/stat.h>
#include "star_edit.hpp"

#include "playplay/console/models.hpp"
#include "playplay/edit/ai.hpp"
#include "playplay/edit/render.hpp"
#include "playplay/edit/json.hpp"
#include "playplay/mesh/connect.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace playplay::console {

using namespace desk;

namespace {

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
        s.pop_back();
    std::size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a])))
        ++a;
    return s.substr(a);
}

bool has_space(const std::string& s) {
    for (unsigned char c : s)
        if (std::isspace(c) || c < 0x20 || c == 0x7f)
            return true;
    return false;
}

const char* const kKeyNames[] = {"OPENROUTER_API_KEY", "ANTHROPIC_API_KEY", "GEMINI_API_KEY"};
const char* const kKeyLabels[] = {"OpenRouter", "Anthropic", "Gemini"};

std::string env_of(const char* k) {
    const char* v = std::getenv(k);
    return v ? std::string(v) : std::string();
}

/// KEY=value in the model key file (that file's own format: no spaces round
/// the =). An empty value takes the line out. Other lines (routes) stay.
bool set_key_line(const std::string& path, const std::string& key, const std::string& value, std::string* error) {
    std::istringstream in(read_private(path));
    std::string line, out = "# PlayPlay model keys. Readable only by this user.\n";
    bool done = false;
    while (std::getline(in, line)) {
        if (line.rfind("# PlayPlay model keys", 0) == 0 || line.rfind("# Star Edit model keys", 0) == 0)
            continue;
        if (line.rfind(key + "=", 0) == 0) {
            if (!done && !value.empty())
                out += key + "=" + value + "\n";
            done = true;
            continue;
        }
        out += line + "\n";
    }
    if (!done && !value.empty())
        out += key + "=" + value + "\n";
    return write_private(path, out, error);
}

std::string key_in_file(const std::string& path, const std::string& key) {
    std::istringstream in(read_private(path));
    std::string line;
    while (std::getline(in, line))
        if (line.rfind(key + "=", 0) == 0)
            return trim(line.substr(key.size() + 1));
    return {};
}

} // namespace

std::string Desktop::key_file() const {
    if (!cfg_.ai_key_file.empty())
        return cfg_.ai_key_file;
    if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x)
        return std::string(x) + "/playplay/ai-keys";
    if (const char* h = std::getenv("HOME"); h && *h)
        return std::string(h) + "/.config/playplay/ai-keys";
    return {};
}

std::string Desktop::mesh_conf() const {
    if (!cfg_.mesh_config.empty())
        return cfg_.mesh_config;
    return cfg_.state_dir.empty() ? std::string() : cfg_.state_dir + "/mesh.conf";
}

void Desktop::refresh_settings_view() {
    SetView& v = *sv_;
    v.read_frame = frame_;
    const std::string kf = key_file();
    std::string* shown[] = {&v.openrouter, &v.anthropic, &v.gemini};
    for (int i = 0; i < 3; ++i) {
        const std::string in_file = kf.empty() ? std::string() : key_in_file(kf, kKeyNames[i]);
        if (!env_of(kKeyNames[i]).empty())
            *shown[i] = "set in the environment (it wins over the file)";
        else
            *shown[i] = masked(in_file);
    }
    v.routes.clear();
    for (const auto& r : edit::ai::Settings::from_env(kf).routes)
        v.routes.push_back(r.name);
    const std::string mc = mesh_conf();
    v.mesh_name = mc.empty() ? std::string() : conf_value(mc, "name", true);
    v.mesh_bridge = mc.empty() ? std::string() : conf_value(mc, "bridge", true);
    v.mesh_hub = mc.empty() ? std::string() : conf_value(mc, "hub", true);
    v.mesh_token = masked(mc.empty() ? std::string() : conf_value(mc, "token", true));
    // What the mesh service says (it writes this every second or so).
    v.nearby.clear();
    v.syncs.clear();
    v.mesh_running = false;
    if (const std::string st = mesh_state(); !st.empty()) {
        std::ifstream f(st);
        std::stringstream ss;
        ss << f.rdbuf();
        auto j = json::parse(ss.str());
        const auto age = std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::system_clock::now().time_since_epoch())
                             .count() -
                         (j ? (*j)["updated"].as_int() : 0);
        if (j && j->is_object() && age < 30) {
            v.mesh_running = true;
            for (const auto& n : (*j)["nearby"].items())
                v.nearby.push_back({n["name"].str(), n["url"].str(), n["onMesh"].as_bool()});
            for (const auto& s : (*j)["syncs"].items()) {
                std::string line = s["name"].str() + ": ";
                if (s["lastRun"].as_int() == 0)
                    line += "not run yet";
                else if (!s["error"].str().empty())
                    line += s["error"].str();
                else
                    line += std::to_string(s["copied"].as_int()) + " copied, " + std::to_string(s["same"].as_int()) +
                            " already here, " + std::to_string(s["changedFiles"].as_int()) + " changed there, " +
                            std::to_string(s["failed"].as_int()) + " failed";
                v.syncs.push_back(std::move(line));
            }
        }
    }
    v.remote_password = !remote_password_file().empty() && !trim(read_private(remote_password_file())).empty();
    v.share_here = !share_dir().empty();
    v.share_state.clear();
    if (v.share_here) {
        // Written by the system's share service (root), read-only to us.
        if (std::FILE* f = std::fopen("/run/playplay-share/state", "re")) {
            char buf[64] = {};
            if (std::fgets(buf, sizeof buf, f))
                v.share_state = trim(buf);
            std::fclose(f);
        }
    }
    v.api_token = cfg_.state_dir.empty() ? std::string("off (no state folder)")
                                         : masked(api_token(cfg_.state_dir + "/api-token"));
}

std::string Desktop::remote_password_file() const {
    return cfg_.state_dir.empty() ? std::string() : cfg_.state_dir + "/remote-password";
}

std::string Desktop::share_dir() const {
    // Only where the image set up the share service: it made this folder.
    if (cfg_.state_dir.empty())
        return {};
    const std::string d = cfg_.state_dir + "/share";
    struct stat st {};
    if (::lstat(d.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
        return {};
    return d;
}

void Desktop::set_share(bool on) {
    const std::string d = share_dir();
    if (d.empty()) {
        sv_->status = "Windows file sharing isn't installed on this machine.";
        return;
    }
    std::string err;
    // The share service (root) watches this file and starts or stops Samba.
    if (!write_private(d + "/want", on ? "on\n" : "off\n", &err)) {
        sv_->status = "Couldn't change Windows file sharing: " + err;
        return;
    }
    set_.share = on;
    save_settings();
    sv_->status = on ? "Windows file sharing is starting. Windows computers sign in as studio with the share password."
                     : "Windows file sharing is off.";
    sv_->read_frame = -1000;
}

void Desktop::save_share_password() {
    std::string& f = fields_[std::size_t(SetSharePass)];
    const std::string pw = f;
    f.clear();
    const std::string d = share_dir();
    if (d.empty()) {
        sv_->status = "Windows file sharing isn't installed on this machine.";
        return;
    }
    if (pw.size() < 10 || pw.size() > 64) {
        sv_->status = "The sharing password needs 10 to 64 characters.";
        return;
    }
    for (const char c : pw)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) {
            sv_->status = "The sharing password can't hold control characters.";
            return;
        }
    std::string err;
    // Handed to the share service, which sets it in Samba and deletes this file.
    if (!write_private(d + "/password", pw + "\n", &err)) {
        sv_->status = "Couldn't save the sharing password: " + err;
        return;
    }
    sv_->status = "Sharing password saved for the user studio.";
    sv_->read_frame = -1000;
}

void Desktop::save_remote_password() {
    std::string& f = fields_[std::size_t(SetRemotePass)];
    const std::string pw = f;
    f.clear();
    const std::string path = remote_password_file();
    if (path.empty()) {
        sv_->status = "There is no state folder to keep a password in, so remote desktop is off here.";
        return;
    }
    if (pw.size() < 10 || pw.size() > 128) {
        sv_->status = "The remote desktop password needs 10 to 128 characters.";
        return;
    }
    const std::string h = hash_password(pw);
    std::string err;
    if (h.empty() || !write_private(path, h + "\n", &err)) {
        sv_->status = "Couldn't save the password: " + (err.empty() ? std::string("no random numbers") : err);
        return;
    }
    sv_->status = set_.remote ? "Remote desktop password saved. Anyone signed in with the old one is signed out."
                              : "Remote desktop password saved. Turn remote desktop on to use it.";
    sv_->read_frame = -1000;
}

void Desktop::save_settings() {
    if (cfg_.state_dir.empty()) {
        sv_->status = "Changed for now; there is no state folder to keep it in.";
        return;
    }
    std::string err;
    if (set_.save(cfg_.state_dir + "/console.conf", &err))
        sv_->status = "Saved.";
    else
        sv_->status = "Couldn't save: " + err;
}

void Desktop::save_model_keys() {
    const std::string kf = key_file();
    if (kf.empty()) {
        sv_->status = "There is nowhere to keep keys (no home folder).";
        return;
    }
    const int ids[] = {SetOpenRouter, SetAnthropic, SetGemini};
    int saved = 0;
    for (int i = 0; i < 3; ++i) {
        std::string& f = fields_[std::size_t(ids[i])];
        const std::string k = trim(f);
        if (k.empty())
            continue;
        if (has_space(k) || k.size() < 8 || k.size() > 512) {
            f.clear();
            sv_->status = std::string("That ") + kKeyLabels[i] + " key doesn't look right (no spaces, 8 to 512 characters).";
            sv_->read_frame = -1000;
            return;
        }
        std::string err;
        if (!set_key_line(kf, kKeyNames[i], k, &err)) {
            f.clear();
            sv_->status = "Couldn't save the key: " + err;
            return;
        }
        f.clear();
        ++saved;
    }
    for (int id : ids)
        fields_[std::size_t(id)].clear();
    if (saved == 0) {
        sv_->status = "Type a key first. Empty boxes leave the saved keys as they are.";
        return;
    }
    se_->refresh_harness();
    sv_->status = saved == 1 ? "Key saved." : std::to_string(saved) + " keys saved.";
    sv_->read_frame = -1000;
}

std::string Desktop::mesh_state() const {
    const std::string mc = mesh_conf();
    if (mc.empty())
        return {};
    const std::string st = conf_value(mc, "state", true);
    return st.empty() ? std::string("/run/playplay-mesh/state.json") : st;
}

bool Desktop::join_mesh() {
    std::string& f = fields_[std::size_t(SetMeshJoin)];
    const std::string code = trim(f);
    f.clear();
    if (code.empty())
        return false;
    const std::string mc = mesh_conf();
    if (mc.empty()) {
        sv_->status = "There is no mesh config file to write (no state folder).";
        return true;
    }
    std::string err;
    auto j = mesh::read_join_code(code, &err);
    if (!j) {
        sv_->status = err;
        return true;
    }
    if ((!j->bridge.empty() && !set_conf_value(mc, "bridge", j->bridge, &err)) ||
        (!j->hub.empty() && !set_conf_value(mc, "hub", j->hub, &err)) || !set_conf_value(mc, "token", j->token, &err)) {
        sv_->status = "Couldn't save the join code: " + err;
        return true;
    }
    sv_->status = "Joined: the bridge, hub and token are saved. The mesh service starts (or starts again) with them by itself.";
    sv_->read_frame = -1000;
    return true;
}

void Desktop::mesh_sync_now(std::string* note) {
    const std::string st = mesh_state();
    std::string msg;
    if (st.empty()) {
        msg = "There is no mesh config yet.";
    } else {
        std::ofstream(std::filesystem::path(st).parent_path() / "sync-now") << "now\n";
        msg = "Asked the mesh service to run every sync rule now.";
    }
    if (note)
        *note = msg;
    else
        sv_->status = msg;
}

void Desktop::add_nearby(std::size_t i) {
    if (i >= sv_->nearby.size())
        return;
    const auto& n = sv_->nearby[i];
    const std::string mc = mesh_conf();
    // The name goes in a "NAME:URL" line, so keep it to plain text with no colon.
    std::string name;
    for (char c : n.name)
        if (c != ':' && c != '=' && static_cast<unsigned char>(c) >= 0x20)
            name += c;
    name = trim(name);
    std::string err;
    if (mc.empty() || name.empty() || n.url.rfind("http://", 0) != 0 ||
        !add_conf_line(mc, "node", name + ":" + n.url, &err)) {
        sv_->status = "Couldn't add " + n.name + (err.empty() ? "" : ": " + err);
        return;
    }
    sv_->status = "Added " + name + " as a mesh node. It shows in Files once the mesh service starts again with it.";
    sv_->read_frame = -1000;
}

void Desktop::save_mesh() {
    // A pasted join code fills the bridge, hub and token by itself.
    const bool joined = join_mesh();
    const std::string mc = mesh_conf();
    if (mc.empty()) {
        sv_->status = "There is no mesh config file to write (no state folder).";
        return;
    }
    struct Entry {
        int field;
        const char* key;
        std::size_t max;
    };
    const Entry entries[] = {{SetMeshName, "name", 64},
                             {SetMeshBridge, "bridge", 256},
                             {SetMeshHub, "hub", 256},
                             {SetMeshToken, "token", 512}};
    // Check every box before writing any of them.
    for (const Entry& e : entries) {
        const std::string val = trim(fields_[std::size_t(e.field)]);
        if (val.empty())
            continue;
        const bool bad_space = e.field == SetMeshName ? val.find('\n') != std::string::npos : has_space(val);
        if (bad_space || val.size() > e.max || val.find('=') != std::string::npos ||
            (e.field == SetMeshToken && val.size() < 8)) {
            if (e.field == SetMeshToken)
                fields_[std::size_t(e.field)].clear();
            sv_->status = std::string("The mesh ") + e.key + " doesn't look right.";
            return;
        }
    }
    int saved = 0;
    for (const Entry& e : entries) {
        std::string& f = fields_[std::size_t(e.field)];
        const std::string val = trim(f);
        f.clear();
        if (val.empty())
            continue;
        std::string err;
        if (!set_conf_value(mc, e.key, val, &err)) {
            sv_->status = "Couldn't save the mesh settings: " + err;
            return;
        }
        ++saved;
    }
    if (saved == 0 && joined)
        return;
    sv_->status = saved == 0 ? "Type in a box first. Empty boxes leave the saved values as they are."
                             : "Mesh settings saved. The mesh service starts again with them by itself.";
    sv_->read_frame = -1000;
}

void Desktop::settings_click(std::uint32_t what) {
    switch (what) {
    case 0:
        save_model_keys();
        return;
    case 1: {
        refresh_settings_view();
        const auto& r = sv_->routes;
        if (r.empty())
            return;
        std::size_t at = 0;
        while (at < r.size() && r[at] != set_.ai_route)
            ++at;
        set_.ai_route = r[(at + 1) % r.size()];
        ai_route_->set(set_.ai_route);
        break;
    }
    case 2: set_.ai_on_air = !set_.ai_on_air; break;
    case 3: set_.ai_remove = !set_.ai_remove; break;
    case 4: set_.clock_24h = !set_.clock_24h; break;
    case 5: set_.clock_seconds = !set_.clock_seconds; break;
    case 6: set_.clock_date = !set_.clock_date; break;
    case 7: set_.cpu_alert_pct = std::max(50, set_.cpu_alert_pct - 5); break;
    case 8: set_.cpu_alert_pct = std::min(100, set_.cpu_alert_pct + 5); break;
    case 9: set_.disk_alert_pct = std::max(50, set_.disk_alert_pct - 2); break;
    case 10: set_.disk_alert_pct = std::min(100, set_.disk_alert_pct + 2); break;
    case 11:
        save_mesh();
        return;
    case 12: {
        if (cfg_.state_dir.empty()) {
            sv_->status = "The API is off here (no state folder).";
            return;
        }
        const std::string t = api_token(cfg_.state_dir + "/api-token", true);
        if (t.empty()) {
            sv_->status = "Couldn't make a new API token.";
            return;
        }
        if (on_new_api_token)
            on_new_api_token(t);
        sv_->status = "New API token made. The old one stops working now; playplayctl reads the new one by itself.";
        sv_->read_frame = -1000;
        return;
    }
    case 13:
    case 14:
    case 15: {
        const int i = int(what) - 13;
        const std::string kf = key_file();
        std::string err;
        if (kf.empty() || !set_key_line(kf, kKeyNames[i], "", &err)) {
            sv_->status = "Couldn't clear the key: " + err;
            return;
        }
        se_->refresh_harness();
        sv_->status = std::string(kKeyLabels[i]) + " key cleared.";
        sv_->read_frame = -1000;
        return;
    }
    case 16:
        save_mesh();
        return;
    case 17: {
        const std::string mc = mesh_conf();
        const std::string code = mc.empty() ? std::string()
                                            : mesh::make_join_code({conf_value(mc, "bridge", true),
                                                                    conf_value(mc, "hub", true),
                                                                    conf_value(mc, "token", true)});
        if (code.empty()) {
            sv_->status = "This box has no mesh token yet, so there is no join code to give.";
            return;
        }
        sv_->join_code = code;
        sv_->join_code_until = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count() +
                               30000;
        sv_->status = "The join code is as secret as the token. It goes away from the screen in 30 seconds.";
        return;
    }
    case 18:
        mesh_sync_now();
        return;
    case 20:
    case 21:
    case 22:
    case 23:
        add_nearby(what - 20);
        return;
    case 24:
        set_.remote = !set_.remote;
        break;
    case 25:
        save_remote_password();
        return;
    case 26: set_.remote_fps = std::max(1, set_.remote_fps - (set_.remote_fps > 10 ? 5 : 1)); break;
    case 27: set_.remote_fps = std::min(30, set_.remote_fps + (set_.remote_fps >= 10 ? 5 : 1)); break;
    case 29:
        set_share(!set_.share);
        return;
    case 30:
        save_share_password();
        return;
    case 31: {
        const auto& sc = edit::render::scalers();
        auto it = std::find(sc.begin(), sc.end(), set_.render_scaler);
        set_render_scaler(it == sc.end() || it + 1 == sc.end() ? sc.front() : *(it + 1));
        break;
    }
    case 36: {
        // The render frame rate: as it comes, then each named rate.
        const auto& rs = edit::render::render_rates();
        auto it = std::find(rs.begin(), rs.end(), set_.render_rate);
        const std::string next = set_.render_rate.empty() ? rs.front() : it == rs.end() || it + 1 == rs.end() ? std::string() : *(it + 1);
        set_render_retime(next, set_.render_retime);
        break;
    }
    case 37: {
        const auto& rt = edit::render::retimers();
        auto it = std::find(rt.begin(), rt.end(), set_.render_retime);
        set_render_retime(set_.render_rate, it == rt.end() || it + 1 == rt.end() ? rt.front() : *(it + 1));
        break;
    }
    case 32: {
        // Best installed, then each installed model in turn.
        const auto files = models_->whisper_files();
        if (files.empty()) {
            sv_->status = "Download a Whisper model first (the Model row below).";
            return;
        }
        auto it = std::find(files.begin(), files.end(), set_.whisper_model);
        set_.whisper_model = set_.whisper_model.empty() ? files.front()
                             : it == files.end() || it + 1 == files.end() ? std::string()
                                                                         : *(it + 1);
        break;
    }
    case 33:
        if (!models_->catalog().empty())
            model_pick_ = (model_pick_ + 1) % models_->catalog().size();
        return;
    case 34: {
        const auto& cat = models_->catalog();
        if (cat.empty())
            return;
        const ModelInfo& mi = cat[model_pick_ % cat.size()];
        std::string err;
        if (models_->status(mi.id).state == ModelStore::Status::State::Installed) {
            if (!models_->remove(mi.id, &err)) {
                sv_->status = "Couldn't remove " + mi.label + ": " + err;
                return;
            }
            if (set_.whisper_model == mi.file)
                set_.whisper_model.clear();
            sv_->status = mi.label + " removed. It can be downloaded again.";
            break;
        }
        sv_->status = models_->get(mi.id, &err) ? "Downloading " + mi.label + "." : "Couldn't download: " + err;
        return;
    }
    case 35:
        models_->cancel();
        sv_->status = "Download stopped.";
        return;
    case 28: {
        const std::string path = remote_password_file();
        std::string err;
        if (path.empty() || !write_private(path, "", &err)) {
            sv_->status = "Couldn't clear the password: " + err;
            return;
        }
        sv_->status = "Remote desktop password cleared. Nobody can sign in, and anyone watching is signed out.";
        sv_->read_frame = -1000;
        return;
    }
    case 38: set_.link_server = !set_.link_server; break;
    default:
        if (what == 39 || what == 40 || what >= 1000)
            link_click(what);
        return;
    }
    save_settings();
}

} // namespace playplay::console
