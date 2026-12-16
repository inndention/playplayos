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
#include "star_edit.hpp"

#include "playplay/edit/ai.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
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
    v.api_token = cfg_.state_dir.empty() ? std::string("off (no state folder)")
                                         : masked(api_token(cfg_.state_dir + "/api-token"));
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

void Desktop::save_mesh() {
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
    sv_->status = saved == 0 ? "Type in a box first. Empty boxes leave the saved values as they are."
                             : "Mesh settings saved. The mesh service picks them up when it next starts.";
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
    default:
        return;
    }
    save_settings();
}

} // namespace playplay::console
