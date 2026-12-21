// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The Inputs and outputs window and the io.* actions: which camera feeds
// each camera source, which control surfaces are kept for bindings, what
// each button or knob does, and where program is streamed or recorded.
// Bindings run on the console thread, through the same actions an
// operator's click uses, so a surface can do nothing a script couldn't.
#include "desktop_parts.hpp"

#include "playplay/console/out_shape.hpp"
#include "playplay/console/audio.hpp"
#include "playplay/console/net.hpp"
#include "playplay/console/ndi.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace playplay::console {

using namespace desk;

namespace {

ActionParam P(std::string name, std::string type, std::string help, bool required = false,
              std::vector<std::string> choices = {}) {
    return ActionParam{std::move(name), std::move(type), std::move(help), required, std::move(choices)};
}

json::Value camera_json(const CameraInfo& c) {
    json::Value o = json::Value::object();
    o["name"] = c.name;
    o["want"] = c.want;
    o["device"] = c.device;
    o["device_name"] = c.device_name;
    o["state"] = c.state;
    o["frames"] = std::int64_t(c.frames);
    return o;
}

json::Value output_json(const OutputInfo& o) {
    json::Value v = json::Value::object();
    v["name"] = o.cfg.name;
    v["kind"] = o.cfg.kind;
    v["target"] = o.cfg.target;
    v["kbps"] = std::int64_t(o.cfg.kbps);
    v["on"] = o.cfg.on;
    v["source"] = o.cfg.source;
    v["size"] = o.cfg.size;
    v["stretch"] = o.cfg.stretch;
    v["rate"] = o.cfg.rate;
    v["retime"] = o.cfg.retime;
    v["state"] = o.state;
    v["bytes"] = std::int64_t(o.bytes);
    return v;
}

json::Value binding_json(const Binding& b) {
    json::Value v = json::Value::object();
    v["trigger"] = b.trigger;
    v["action"] = b.action;
    v["label"] = b.label;
    v["args"] = json::parse(b.args).value_or(json::Value::object());
    return v;
}

const char* const kNoHub = "the I/O hub isn't running";
const char* const kNoNet = "network cameras aren't running";

json::Value netcam_json(const NetCam& c, bool has_password) {
    json::Value o = json::Value::object();
    o["id"] = c.id;
    o["name"] = c.name;
    o["url"] = c.url;
    o["onvif"] = c.onvif;
    o["user"] = c.user;
    o["password_set"] = has_password; // the password itself is never given out
    o["ptz"] = c.ptz;
    o["ptz_host"] = c.ptz_host;
    o["ptz_port"] = std::int64_t(c.ptz_port);
    o["state"] = c.state;
    return o;
}

json::Value source_json(const NetSource& x) {
    json::Value o = json::Value::object();
    o["kind"] = std::string(to_string(x.kind));
    o["id"] = x.id;
    o["name"] = x.name;
    o["model"] = x.model;
    o["address"] = x.address;
    o["service"] = x.service;
    o["url"] = x.url;
    o["ptz"] = x.ptz;
    return o;
}

const char* const kNoAudio = "sound isn't running on this console";

json::Value audio_json(const AudioStatus& a, const std::vector<SoundDevice>& devs) {
    json::Value o = json::Value::object();
    o["program_out"] = a.program_out;
    o["monitor_out"] = a.monitor_out;
    o["virtual_out"] = a.virtual_out;
    o["state"] = a.state;
    o["peak"] = double(a.peak);
    json::Value ins = json::Value::array();
    for (const auto& i : a.inputs) {
        json::Value x = json::Value::object();
        x["device"] = i.cfg.device;
        x["follow"] = i.cfg.follow;
        x["gain_db"] = std::int64_t(i.cfg.gain_db);
        x["state"] = i.state;
        x["peak"] = double(i.peak);
        x["heard"] = i.heard;
        ins.push(std::move(x));
    }
    o["inputs"] = std::move(ins);
    json::Value cards = json::Value::array();
    for (const auto& d : devs) {
        json::Value x = json::Value::object();
        x["device"] = d.device;
        x["label"] = d.label;
        x["playback"] = d.playback;
        x["capture"] = d.capture;
        cards.push(std::move(x));
    }
    o["devices"] = std::move(cards);
    return o;
}

} // namespace

std::string Desktop::act_audio(const std::string& action, const json::Value& args) {
    const ActionResult r = act_->call(action, args, "operator");
    iv_->read_frame = -1000;
    return r.ok ? std::string() : r.error;
}

void Desktop::refresh_io_view() {
    if (!io_)
        return;
    IoView& v = *iv_;
    v.read_frame = frame_;
    v.cameras = io_->cameras();
    v.devices = io_->devices();
    v.claims = io_->claims();
    v.bindings = io_->bindings();
    v.outputs = io_->outputs();
    v.screens = io_->spare_screens();
    v.cams = io_->spare_virtual();
    v.virtual_sound = virtual_sound_ready(cfg_.asound_root);
    if (audio_) {
        v.sound = sound_devices(cfg_.asound_root);
        v.audio = audio_->status();
    }
    v.learning = io_->learning();
    v.learned = io_->learned();
    v.ptz.assign(v.cameras.size(), false);
    if (net_) {
        v.found = net_->found();
        v.netcams = net_->cams();
        v.searching = net_->searching();
        for (std::size_t i = 0; i < v.cameras.size(); ++i)
            if (const auto d = io_cam_device(i))
                v.ptz[i] = net_->has_ptz(*d);
    }
}

std::optional<VideoDevice> Desktop::io_cam_device(std::size_t slot) const {
    if (!io_)
        return std::nullopt;
    const auto cams = io_->cameras();
    if (slot >= cams.size() || cams[slot].device.empty())
        return std::nullopt;
    for (const auto& d : io_->devices().video)
        if (d.id == cams[slot].device)
            return d;
    return std::nullopt;
}

std::string Desktop::io_ptz(std::size_t slot, int what, double a, double b, double c, int ms) {
    if (!io_)
        return kNoHub;
    if (!net_)
        return kNoNet;
    const auto d = io_cam_device(slot);
    if (!d)
        return "camera " + std::to_string(slot + 1) + " has no camera on it";
    if (!net_->has_ptz(*d))
        return d->name + " has no pan, tilt or zoom";
    std::string err;
    bool ok = false;
    if (what == 0)
        ok = net_->ptz_move(*d, a, b, c, ms, &err);
    else if (what == 1)
        ok = net_->ptz_preset(*d, int(a), b != 0, &err);
    else
        ok = net_->ptz_home(*d, &err);
    return ok ? std::string() : err;
}

std::string Desktop::io_bind(const std::string& trigger, const std::string& action, const std::string& args,
                             const std::string& label) {
    if (!io_)
        return kNoHub;
    const auto spec = act_->spec(action);
    if (!spec || spec->internal)
        return "there is no action called " + action;
    if (spec->risk == Risk::Remove)
        return action + " removes things, so a button can't run it";
    if (action.rfind("io.", 0) == 0 && action != "io.camera_assign" && action != "io.output_set" &&
        action.rfind("io.ptz", 0) != 0)
        return "a button can't change the bindings or the devices";
    const auto parsed = json::parse(bind_args(args.empty() ? "{}" : args, 0));
    if (!parsed || !parsed->is_object())
        return "the arguments must be a JSON object, like {\"source\": 2}";
    const std::string bad = check_args(*spec, *parsed);
    if (!bad.empty() && !binding_uses_value(args))
        return bad;
    Binding b;
    b.trigger = trigger;
    b.action = action;
    b.args = args.empty() ? "{}" : args;
    b.label = label.empty() ? action : label;
    std::string err;
    if (!io_->bind(std::move(b), &err))
        return err;
    return {};
}

void Desktop::io_tick() {
    if (!io_)
        return;
    for (auto& [level, text] : io_->take_alerts())
        alert(level, text, "io");
    if (net_) {
        for (auto& [level, text] : net_->take_alerts())
            alert(level, text, "io");
        if (net_->generation() != net_gen_) {
            net_gen_ = net_->generation();
            auto cams = net_->video_devices();
            std::map<std::string, std::string> nodes;
            for (const auto& c : cams)
                nodes[c.id] = c.node;
            io_->set_network(std::move(cams));
            // A camera whose address changed starts afresh.
            for (const auto& [id, node] : nodes)
                if (auto it = net_nodes_.find(id); it != net_nodes_.end() && it->second != node)
                    io_->reopen(id);
            net_nodes_ = std::move(nodes);
            iv_->read_frame = -1000;
        }
    }
    const auto fired = io_->take_fired();
    if (fired.empty())
        return;
    const auto binds = io_->bindings();
    for (const TriggerEvent& e : fired) {
        const auto b = std::find_if(binds.begin(), binds.end(), [&](const Binding& x) { return x.trigger == e.trigger; });
        if (b == binds.end())
            continue;
        const auto spec = act_->spec(b->action);
        if (!spec || spec->internal || spec->risk == Risk::Remove) {
            alert("warning", (b->label.empty() ? b->trigger : b->label) + ": that action can't run from a button", "io");
            continue;
        }
        const auto args = json::parse(bind_args(b->args, e.value));
        if (!args || !args->is_object()) {
            alert("warning", b->label + ": its arguments aren't a JSON object", "io");
            continue;
        }
        const ActionResult r = act_->call(b->action, *args, "surface:" + (e.device.empty() ? e.trigger : e.device));
        if (!r.ok)
            alert("warning", (b->label.empty() ? b->action : b->label) + ": " + r.error, "io");
    }
    iv_->read_frame = -1000;
}

std::vector<std::pair<std::string, std::string>> Desktop::route_sources() const {
    std::vector<std::pair<std::string, std::string>> out = {{"program", "Program"}, {"preview", "Preview"}};
    for (std::size_t i = 0; i < st_.sources.size() && i < 64; ++i)
        out.emplace_back("input:" + std::to_string(i + 1), st_.sources[i]);
    if (mv_book_)
        for (const MvLayout& l : mv_book_->layouts())
            out.emplace_back("multiview:" + std::to_string(l.slot), "Multiviewer " + l.name);
    return out;
}

std::string Desktop::act_route(const std::string& output, const std::string& source) {
    json::Value a = json::Value::object();
    a["output"] = output;
    a["source"] = source;
    const ActionResult r = act_->call("io.route", a, "operator");
    iv_->read_frame = -1000;
    return r.ok ? std::string() : r.error;
}

std::string Desktop::route_label(const std::string& source) const {
    for (const auto& [key, label] : route_sources())
        if (key == source)
            return label;
    return source;
}

void Desktop::io_click(std::uint32_t what) {
    if (!io_)
        return;
    refresh_io_view();
    const IoView& v = *iv_;
    std::string err;
    if (what < 7) {
        io_tab_ = what;
        io_status_.clear();
    } else if (what >= 4000 && what < 4800) {
        // The Sound tab.
        if (!audio_) {
            io_status_ = kNoAudio;
            return;
        }
        const std::uint32_t k = what % 100, band = what / 100 * 100;
        json::Value a = json::Value::object();
        std::string done, act;
        auto device_at = [&](std::uint32_t i) -> std::string { return i < v.sound.size() ? v.sound[i].device : ""; };
        if (band == 4700 && k == 0) {
            // Other programs hear program sound as a microphone.
            const bool on = v.audio.virtual_out != "off" && !v.audio.virtual_out.empty();
            a["role"] = "virtual";
            a["device"] = on ? std::string("off") : std::string(kVirtualMicOut);
            act = "io.audio_out";
            done = on ? "Other programs no longer hear program sound"
                      : "Other programs can record program sound from the PlayPlay microphone (hw:PlayPlay,1,0)";
        } else if (band == 4700 && k == 1) {
            // What other programs play into the loopback becomes an input.
            a["device"] = std::string(kAppSoundIn);
            act = "io.audio_in";
            done = "Added the sound other programs play into hw:PlayPlay,0,1. It is heard always.";
        } else if (band == 4000 || band == 4100) {
            a["role"] = band == 4000 ? "program" : "monitor";
            a["device"] = k == 99 ? std::string("off") : k == 98 ? std::string("default") : device_at(k);
            if (a["device"].str().empty())
                return;
            act = "io.audio_out";
            done = std::string(band == 4000 ? "Program" : "Monitor") + " sound now goes to " +
                   (a["device"].str() == "off" ? std::string("nothing") : a["device"].str());
        } else if (band == 4200) {
            a["device"] = device_at(k);
            if (a["device"].str().empty())
                return;
            act = "io.audio_in";
            done = "Added " + a["device"].str() + ". It is heard always; press its button to have it follow a camera.";
        } else if (k < v.audio.inputs.size()) {
            const AudioInConfig& c = v.audio.inputs[k].cfg;
            a["device"] = c.device;
            if (band == 4300) {
                std::vector<std::string> order = {"always"};
                for (const auto& [key, label] : route_sources())
                    if (key.rfind("input:", 0) == 0)
                        order.push_back(key);
                order.push_back("off");
                auto at = std::find(order.begin(), order.end(), c.follow);
                const std::string next = at == order.end() || at + 1 == order.end() ? order.front() : *(at + 1);
                a["follow"] = next;
                act = "io.audio_in";
                done = c.device + (next == "always" ? std::string(" is heard always")
                                   : next == "off" ? std::string(" is muted")
                                                   : " is heard while " + route_label(next) + " is on program");
            } else if (band == 4400 || band == 4500) {
                const int g = std::clamp(c.gain_db + (band == 4400 ? -3 : 3), -60, 20);
                a["gain_db"] = std::int64_t(g);
                act = "io.audio_in";
                done = c.device + " at " + std::to_string(g) + " dB";
            } else if (band == 4600) {
                act = "io.audio_remove";
                done = "Removed " + c.device;
            }
        }
        if (act.empty())
            return;
        const std::string why = act_audio(act, a);
        io_status_ = why.empty() ? done : why;
        return;
    } else if (what >= 10 && what < 40) {
        // Cycle the camera source through: any camera, each device, nothing.
        const std::size_t slot = what - 10;
        if (slot >= v.cameras.size())
            return;
        std::vector<std::string> order = {"auto"};
        for (const auto& d : v.devices.video)
            order.push_back(d.id);
        order.push_back("none");
        auto at = std::find(order.begin(), order.end(), v.cameras[slot].want);
        const std::string next = at == order.end() || at + 1 == order.end() ? order.front() : *(at + 1);
        io_status_ = io_->assign_camera(slot, next, &err) ? v.cameras[slot].name + " now uses " +
                                                                  (next == "auto" ? std::string("any free camera") : next)
                                                            : err;
    } else if (what == 40) {
        io_->rescan();
        io_status_ = "Looked again";
    } else if (what >= 100 && what < 200) {
        const std::size_t i = what - 100;
        if (i >= v.devices.inputs.size())
            return;
        const InputDevice& d = v.devices.inputs[i];
        const bool on = !v.claimed(d.id);
        io_status_ = io_->claim(d.id, on, &err) ? d.name + (on ? " is kept for bindings now" : " types and points again")
                                                : err;
    } else if (what == 200) {
        io_->learn(!v.learning);
        if (!v.learning)
            io_->clear_learned();
        io_status_ = v.learning ? "Stopped learning" : "Press the button, key, pad or knob";
    } else if (what == 201) {
        std::string trig = v.learned;
        if (const auto sp = trig.find(' '); sp != std::string::npos)
            trig.resize(sp);
        if (trig.empty()) {
            io_status_ = "Learn a button first";
        } else {
            std::string action = fields_[IoAction];
            while (!action.empty() && action.back() == ' ')
                action.pop_back();
            err = io_bind(trig, action, fields_[IoArgs], {});
            if (err.empty()) {
                io_status_ = trig + " now runs " + action;
                fields_[IoAction].clear();
                fields_[IoArgs].clear();
                io_->clear_learned();
            } else {
                io_status_ = err;
            }
        }
    } else if (what >= 300 && what < 400) {
        const std::size_t i = what - 300;
        if (i < v.bindings.size()) {
            io_->unbind(v.bindings[i].trigger);
            io_status_ = "Removed the binding for " + v.bindings[i].trigger;
        }
    } else if (what == 400) {
        OutputConfig c;
        c.name = fields_[IoOutName];
        c.kind = output_kinds()[io_kind_ % output_kinds().size()];
        c.target = fields_[IoOutTarget];
        if (!fields_[IoOutRate].empty())
            c.kbps = std::atoi(fields_[IoOutRate].c_str());
        if (io_->add_output(c, &err)) {
            io_status_ = "Added " + c.name + ". Press Off to start it.";
            fields_[IoOutName].clear();
            fields_[IoOutTarget].clear();
            fields_[IoOutRate].clear();
        } else {
            io_status_ = err;
        }
    } else if (what == 401) {
        io_kind_ = (io_kind_ + 1) % output_kinds().size();
    } else if (what >= 500 && what < 1000) {
        const std::size_t i = (what - 500) / 4;
        if (i >= v.outputs.size())
            return;
        const OutputConfig& c = v.outputs[i].cfg;
        const std::uint32_t part = (what - 500) % 4;
        if (part == 0) {
            io_status_ = io_->set_output(c.name, !c.on, &err) ? c.name + (c.on ? " stopped" : " started") : err;
        } else if (part == 1) {
            if (io_->remove_output(c.name))
                io_status_ = "Removed " + c.name;
        } else if (part == 2) {
            // Step the output to the next source.
            const auto srcs = route_sources();
            std::size_t at = 0;
            while (at < srcs.size() && srcs[at].first != c.source)
                ++at;
            const std::string next = srcs[at + 1 < srcs.size() ? at + 1 : 0].first;
            err = act_route(c.name, next);
            io_status_ = err.empty() ? c.name + " now carries " + route_label(next) : err;
        } else if (part == 3) {
            // Step a picture output to the next shape preset.
            const auto& ps = shape_presets();
            std::size_t at = 0;
            while (at < ps.size() && !(ps[at].size == c.size && ps[at].stretch == c.stretch &&
                                       ps[at].rate == c.rate && ps[at].retime == c.retime))
                ++at;
            const ShapePreset& n = ps[at + 1 < ps.size() ? at + 1 : 0];
            json::Value a = json::Value::object();
            a["name"] = c.name;
            a["size"] = n.size;
            a["stretch"] = n.stretch;
            a["rate"] = n.rate;
            a["retime"] = n.retime;
            const ActionResult r = act_->call("io.output_shape", a, "operator");
            iv_->read_frame = -1000;
            io_status_ = r.ok ? c.name + " now goes out " + shape_label(n.size, n.stretch, n.rate, n.retime) : r.error;
        }
    } else if (what >= 2000 && what < 2000 + 16 * 66) {
        // The routing grid: a row per output, a column per source.
        const std::size_t row = (what - 2000) / 66, col = (what - 2000) % 66;
        const auto srcs = route_sources();
        if (row >= v.outputs.size() || col >= srcs.size())
            return;
        const OutputConfig& c = v.outputs[row].cfg;
        err = act_route(c.name, srcs[col].first);
        io_status_ = err.empty() ? c.name + " now carries " + srcs[col].second : err;
    } else if (what >= 1000 && what < 1100) {
        // The PTZ pad on the Cameras tab.
        std::vector<std::size_t> with;
        for (std::size_t i = 0; i < v.ptz.size(); ++i)
            if (v.ptz[i])
                with.push_back(i);
        if (with.empty()) {
            io_status_ = "No camera on a camera source has pan, tilt or zoom";
        } else {
            if (std::find(with.begin(), with.end(), io_ptz_cam_) == with.end())
                io_ptz_cam_ = with.front();
            const std::size_t slot = io_ptz_cam_;
            const std::string who = slot < v.cameras.size() ? v.cameras[slot].name : "camera";
            constexpr int kNudge = 400; // ms a click keeps it moving
            if (what == 1000) {
                auto at = std::find(with.begin(), with.end(), io_ptz_cam_);
                io_ptz_cam_ = (at == with.end() || at + 1 == with.end()) ? with.front() : *(at + 1);
                io_status_ = "PTZ now drives " + v.cameras[io_ptz_cam_].name;
            } else if (what >= 1001 && what <= 1006) {
                const double pan = what == 1001 ? -0.5 : what == 1002 ? 0.5 : 0;
                const double tilt = what == 1003 ? 0.5 : what == 1004 ? -0.5 : 0;
                const double zoom = what == 1005 ? 0.5 : what == 1006 ? -0.5 : 0;
                err = io_ptz(slot, 0, pan, tilt, zoom, kNudge);
                io_status_ = err.empty() ? who + ": moving" : err;
            } else if (what == 1007) {
                err = io_ptz(slot, 2);
                io_status_ = err.empty() ? who + ": going home" : err;
            } else if (what == 1008) {
                io_ptz_save_ = !io_ptz_save_;
                io_status_ = io_ptz_save_ ? "The preset buttons now save where the camera points"
                                          : "The preset buttons go to their positions again";
            } else if (what >= 1011 && what <= 1016) {
                const int n = int(what - 1010);
                err = io_ptz(slot, 1, n, io_ptz_save_ ? 1 : 0);
                io_status_ = err.empty() ? who + (io_ptz_save_ ? ": saved preset " : ": preset ") + std::to_string(n) : err;
                io_ptz_save_ = false;
            }
        }
    } else if (what >= 1100 && what < 1400) {
        // The Network tab.
        if (!net_) {
            io_status_ = kNoNet;
        } else if (what == 1100) {
            net_->scan_now();
            io_status_ = "Searching the network for cameras and NDI sources";
        } else if (what == 1101) {
            io_ptz_kind_ = (io_ptz_kind_ + 1) % ptz_kinds().size();
        } else if (what == 1102) {
            NetCam c;
            c.name = fields_[NetName];
            c.url = fields_[NetUrl];
            c.onvif = fields_[NetOnvif];
            c.user = fields_[NetUser];
            c.ptz = ptz_kinds()[io_ptz_kind_ % ptz_kinds().size()];
            c.ptz_host = fields_[NetPtzHost];
            if (const auto colon = c.ptz_host.rfind(':'); colon != std::string::npos && c.ptz_host.find(':') == colon) {
                const int port = std::atoi(c.ptz_host.c_str() + colon + 1);
                if (port > 0 && port < 65536) {
                    c.ptz_port = std::uint16_t(port);
                    c.ptz_host.resize(colon);
                }
            }
            const std::string pw = fields_[NetPass];
            fields_[NetPass].clear(); // a password never stays in a text box
            if (net_->add_cam(c, pw, &err)) {
                for (int f : {NetName, NetUrl, NetOnvif, NetUser, NetPtzHost})
                    fields_[std::size_t(f)].clear();
                io_ptz_kind_ = 0;
                net_gen_ = 0; // hand the list to the I/O hub on the next tick
                io_->reopen("net-" + device_id(c.name)); // a changed camera starts afresh
                io_status_ = "Added " + c.name + ". Pick it for a camera source on the Cameras tab.";
            } else {
                io_status_ = err;
            }
        } else if (what >= 1200 && what < 1300) {
            const std::size_t i = what - 1200;
            if (i < v.found.size()) {
                const NetSource& x = v.found[i];
                fields_[NetName] = x.name.empty() ? x.address : x.name;
                fields_[NetUrl] = x.kind == NetKind::Ndi ? ndi_node(x.service.empty() ? x.name : x.service) : x.url;
                fields_[NetOnvif] = x.kind == NetKind::Onvif ? x.service : std::string();
                io_ptz_kind_ = 0;
                if (x.kind == NetKind::Onvif && x.ptz)
                    io_ptz_kind_ = 1;
                if (x.kind == NetKind::Ndi && !ndi_available())
                    io_status_ = x.name + " is an NDI source. To use it, install the NDI runtime on this box; "
                                          "PlayPlay OS doesn't ship it.";
                else if (x.kind == NetKind::Ndi)
                    io_status_ = "Filled in " + fields_[NetName] + ". Press Add.";
                else if (x.kind == NetKind::Onvif)
                    io_status_ = "Filled in " + fields_[NetName] + ". Add its user name and password if it has one, then Add.";
                else
                    io_status_ = "Filled in " + fields_[NetName] + ". Press Add.";
            }
        } else if (what >= 1300 && what < 1400) {
            const std::size_t i = what - 1300;
            if (i < v.netcams.size()) {
                net_->remove_cam(v.netcams[i].id);
                net_gen_ = 0;
                io_status_ = "Removed " + v.netcams[i].name;
            }
        }
    }
    iv_->read_frame = -1000;
}

void Desktop::register_io_actions() {
    Actions& A = *act_;
    using R = ActionResult;

    A.add({"io.devices", "Cameras, capture cards, sound devices and control surfaces found on this box.", Risk::Read, {}},
          [this](const json::Value&) {
              if (!io_)
                  return R::fail(kNoHub);
              const Devices d = io_->devices();
              const auto claims = io_->claims();
              json::Value o = json::Value::object();
              json::Value& video = o["video"] = json::Value::array();
              for (const auto& x : d.video) {
                  json::Value v = json::Value::object();
                  v["id"] = x.id;
                  v["name"] = x.name;
                  v["node"] = x.node;
                  v["driver"] = x.driver;
                  json::Value& f = v["formats"] = json::Value::array();
                  for (const auto& s : x.formats)
                      f.push(json::Value(s));
                  video.push(std::move(v));
              }
              json::Value& audio = o["audio"] = json::Value::array();
              for (const auto& x : d.audio) {
                  json::Value v = json::Value::object();
                  v["id"] = x.id;
                  v["name"] = x.name;
                  v["capture"] = x.capture;
                  v["playback"] = x.playback;
                  audio.push(std::move(v));
              }
              json::Value& inputs = o["inputs"] = json::Value::array();
              for (const auto& x : d.inputs) {
                  json::Value v = json::Value::object();
                  v["id"] = x.id;
                  v["name"] = x.name;
                  v["kind"] = std::string(to_string(x.kind));
                  v["node"] = x.node;
                  v["claimed"] = std::find(claims.begin(), claims.end(), x.id) != claims.end();
                  inputs.push(std::move(v));
              }
              return R::done(std::move(o));
          });

    A.add({"io.cameras", "The camera sources, which camera each uses and how it is doing.", Risk::Read, {}},
          [this](const json::Value&) {
              if (!io_)
                  return R::fail(kNoHub);
              json::Value o = json::Value::array();
              for (const auto& c : io_->cameras())
                  o.push(camera_json(c));
              return R::done(std::move(o));
          });

    A.add({"io.camera_assign",
           "Pick what feeds a camera source: \"auto\" (any free camera), \"none\", or a device id from io.devices.",
           Risk::OnAir,
           {P("camera", "integer", "camera source number, from 1", true), P("device", "string", "auto, none or a device id", true)}},
          [this](const json::Value& a) {
              if (!io_)
                  return R::fail(kNoHub);
              const std::int64_t n = a["camera"].as_int(0);
              if (n < 1)
                  return R::fail("cameras count from 1");
              std::string err;
              if (!io_->assign_camera(std::size_t(n - 1), a["device"].str(), &err))
                  return R::fail(err);
              iv_->read_frame = -1000;
              return R::done();
          });

    A.add({"io.rescan", "Look for devices again now (it also happens by itself every couple of seconds).", Risk::Change, {}},
          [this](const json::Value&) {
              if (!io_)
                  return R::fail(kNoHub);
              io_->rescan();
              iv_->read_frame = -1000;
              return R::done();
          });

    A.add({"io.claim",
           "Keep a control device for bindings only (it stops typing and pointing), or give it back. The last "
           "keyboard can't be claimed.",
           Risk::Change,
           {P("device", "string", "input device id from io.devices", true), P("on", "boolean", "true to claim", true)}},
          [this](const json::Value& a) {
              if (!io_)
                  return R::fail(kNoHub);
              std::string err;
              if (!io_->claim(a["device"].str(), a["on"].as_bool(), &err))
                  return R::fail(err);
              iv_->read_frame = -1000;
              return R::done();
          });

    A.add({"io.bindings", "What each button, key, pad and knob does.", Risk::Read, {}}, [this](const json::Value&) {
        if (!io_)
            return R::fail(kNoHub);
        json::Value o = json::Value::array();
        for (const auto& b : io_->bindings())
            o.push(binding_json(b));
        return R::done(std::move(o));
    });

    A.add({"io.bind",
           "Make a trigger run an action. Triggers look like key:DEVICE:CODE, midi:DEVICE:note:CH:N, "
           "midi:DEVICE:cc:CH:N, rel:DEVICE:CODE:+, deck:DEVICE:N or test:NAME (see io.learn). \"$value\" as an "
           "argument's value becomes a fader's position. Actions that remove things can't be bound.",
           Risk::OnAir,
           {P("trigger", "string", "", true), P("action", "string", "e.g. switcher.cut", true),
            P("args", "object", "the action's arguments"), P("label", "string", "what the I/O window calls it")}},
          [this](const json::Value& a) {
              const std::string args = a["args"].is_object() ? json::dump(a["args"]) : std::string("{}");
              const std::string err = io_bind(a["trigger"].str(), a["action"].str(), args, a["label"].str());
              if (!err.empty())
                  return R::fail(err);
              iv_->read_frame = -1000;
              return R::done();
          });

    A.add({"io.unbind", "Take a binding off.", Risk::Change, {P("trigger", "string", "", true)}},
          [this](const json::Value& a) {
              if (!io_)
                  return R::fail(kNoHub);
              if (!io_->unbind(a["trigger"].str()))
                  return R::fail("nothing is bound to " + a["trigger"].str());
              iv_->read_frame = -1000;
              return R::done();
          });

    A.add({"io.learn",
           "Start or stop learning: the next press on any surface is caught instead of run. Returns the last "
           "trigger caught.",
           Risk::Change,
           {P("on", "boolean", "true to start", true)}},
          [this](const json::Value& a) {
              if (!io_)
                  return R::fail(kNoHub);
              const bool on = a["on"].as_bool();
              io_->learn(on);
              if (on)
                  io_->clear_learned();
              json::Value o = json::Value::object();
              o["learning"] = on;
              o["learned"] = io_->learned();
              return R::done(std::move(o));
          });

    A.add({"io.press", "Fire a trigger as if its button was pressed (runs its binding).", Risk::OnAir,
           {P("trigger", "string", "", true), P("value", "integer", "a fader position, 0-127")}},
          [this](const json::Value& a) {
              if (!io_)
                  return R::fail(kNoHub);
              TriggerEvent e;
              e.trigger = a["trigger"].str();
              e.device = "api";
              e.value = int(a["value"].as_int(1));
              io_->inject(std::move(e));
              return R::done();
          });

    A.add({"io.outputs", "Where program goes: streams and recordings, and how each is doing.", Risk::Read, {}},
          [this](const json::Value&) {
              if (!io_)
                  return R::fail(kNoHub);
              json::Value o = json::Value::array();
              for (const auto& x : io_->outputs())
                  o.push(output_json(x));
              return R::done(std::move(o));
          });

    A.add({"io.output_add",
           "Add an output. udp: host:port (multicast works). file: a file name, written into Recordings.",
           Risk::OnAir,
           {P("name", "string", "", true), P("kind", "string", "", true, output_kinds()),
            P("target", "string", "host:port, or a file name", true), P("kbps", "integer", "500-40000, 6000 if left out"),
            P("on", "boolean", "start it now"),
            P("source", "string", "what it carries: program (if left out), preview, input:N for a switcher input, or "
                                   "multiview:N for a saved multiviewer layout (mv.list)")}},
          [this](const json::Value& a) {
              if (!io_)
                  return R::fail(kNoHub);
              OutputConfig c;
              if (!a["source"].str().empty())
                  c.source = a["source"].str();
              c.name = a["name"].str();
              c.kind = a["kind"].str();
              c.target = a["target"].str();
              c.kbps = int(a["kbps"].as_int(6000));
              c.on = a["on"].as_bool();
              std::string err;
              if (!io_->add_output(c, &err))
                  return R::fail(err);
              iv_->read_frame = -1000;
              return R::done();
          });

    A.add({"io.sources", "What outputs can carry: program, preview and each switcher input, with their names.",
           Risk::Read, {}},
          [this](const json::Value&) {
              json::Value out = json::Value::array();
              for (const auto& [key, label] : route_sources()) {
                  json::Value o = json::Value::object();
                  o["source"] = key;
                  o["name"] = label;
                  out.push(std::move(o));
              }
              return R::done(std::move(out));
          });
    A.add({"io.screens",
           "Spare screens plugged into this console (beside its own), by connector name, for display outputs.",
           Risk::Read, {}},
          [this](const json::Value&) {
              if (!io_)
                  return R::fail(kNoHub);
              json::Value out = json::Value::array();
              for (const auto& n : io_->spare_screens())
                  out.push(json::Value(n));
              return R::done(std::move(out));
          });
    A.add({"io.virtual_cameras",
           "Free virtual cameras (PlayPlay Out 1 to 4): other programs on this box (a browser, OBS, a video call) "
           "see each as a webcam. Add an output of kind virtual to send a picture to one.",
           Risk::Read, {}},
          [this](const json::Value&) {
              if (!io_)
                  return R::fail(kNoHub);
              json::Value out = json::Value::array();
              for (const auto& n : io_->spare_virtual())
                  out.push(json::Value(n));
              return R::done(std::move(out));
          });
    A.add({"io.audio",
           "Sound: where program and monitor sound go, the microphones and line inputs with what each follows, "
           "their levels, and the box's sound cards.",
           Risk::Read, {}},
          [this](const json::Value&) {
              if (!audio_)
                  return R::fail(kNoAudio);
              return R::done(audio_json(audio_->status(), sound_devices(cfg_.asound_root)));
          });
    A.add({"io.audio_out",
           "Send program sound (role program), a monitor mix (role monitor) or the virtual microphone other "
           "programs record from (role virtual, device hw:PlayPlay,0,0) to a sound device like hw:1,0 or "
           "default, or off. The playout's own sound follows the program card.",
           Risk::OnAir,
           {P("role", "string", "", true, {"program", "monitor", "virtual"}),
            P("device", "string", "a playback device, or off", true)}},
          [this](const json::Value& a) {
              if (!audio_)
                  return R::fail(kNoAudio);
              std::string err;
              if (!audio_->set_out(a["role"].str(), a["device"].str(), &err))
                  return R::fail(err);
              if (a["role"].str() == "program")
                  playout_follow_audio();
              iv_->read_frame = -1000;
              return R::done();
          });
    A.add({"io.audio_in",
           "Add a microphone or line input (a capture device like hw:1,0), or change one: follow is always, off, "
           "or input:N to be heard only while that switcher input is on program; gain_db is -60 to +20.",
           Risk::OnAir,
           {P("device", "string", "", true), P("follow", "string", "always, off or input:N"),
            P("gain_db", "number", "")}},
          [this](const json::Value& a) {
              if (!audio_)
                  return R::fail(kNoAudio);
              const std::string dev = a["device"].str();
              std::string err;
              bool known = false;
              for (const auto& i : audio_->status().inputs)
                  known = known || i.cfg.device == dev;
              if (!known) {
                  AudioInConfig c;
                  c.device = dev;
                  if (a.find("follow"))
                      c.follow = a["follow"].str();
                  if (a.find("gain_db"))
                      c.gain_db = int(std::lround(a["gain_db"].as_number()));
                  if (!audio_->add_input(std::move(c), &err))
                      return R::fail(err);
              } else {
                  if (a.find("follow") && !audio_->set_follow(dev, a["follow"].str(), &err))
                      return R::fail(err);
                  if (a.find("gain_db") && !audio_->set_gain(dev, int(std::lround(a["gain_db"].as_number())), &err))
                      return R::fail(err);
              }
              iv_->read_frame = -1000;
              return R::done();
          });
    A.add({"io.audio_remove", "Take a microphone or line input out of program sound.", Risk::OnAir,
           {P("device", "string", "", true)}},
          [this](const json::Value& a) {
              if (!audio_)
                  return R::fail(kNoAudio);
              if (!audio_->remove_input(a["device"].str()))
                  return R::fail("there is no input called " + a["device"].str());
              iv_->read_frame = -1000;
              return R::done();
          });
    A.add({"io.route",
           "Send a source out of an output: program, preview, input:N (a switcher input, from 1) or "
           "multiview:N (a saved multiviewer layout, from mv.list). A running output restarts on the new source.",
           Risk::OnAir, {P("output", "string", "the output's name", true), P("source", "string", "", true)}},
          [this](const json::Value& a) {
              if (!io_)
                  return R::fail(kNoHub);
              std::string err;
              if (!io_->route_output(a["output"].str(), a["source"].str(), &err))
                  return R::fail(err);
              iv_->read_frame = -1000;
              return R::done();
          });
    A.add({"io.output_set", "Start or stop an output.", Risk::OnAir,
           {P("name", "string", "", true), P("on", "boolean", "", true)}},
          [this](const json::Value& a) {
              if (!io_)
                  return R::fail(kNoHub);
              std::string err;
              if (!io_->set_output(a["name"].str(), a["on"].as_bool(), &err))
                  return R::fail(err);
              iv_->read_frame = -1000;
              return R::done();
          });

    A.add({"io.output_shape",
           "Stretch and retime a picture output (NDI, display or virtual). size is WxH (empty: as it comes); stretch "
           "picks the filter; rate is a frame rate such as 59.94 or 50 (empty: as it comes); retime blend mixes "
           "neighbouring frames, repeat drops or repeats them. A running output restarts.",
           Risk::OnAir,
           {P("name", "string", "", true), P("size", "string", "e.g. 1920x1080, empty for as it comes"),
            P("stretch", "string", "bicubic if left out", false, stretch_filters()),
            P("rate", "string", "e.g. 59.94, 50, 30000/1001; empty for as it comes"),
            P("retime", "string", "blend if left out", false, retime_modes())}},
          [this](const json::Value& a) {
              if (!io_)
                  return R::fail(kNoHub);
              std::string err;
              if (!io_->shape_output(a["name"].str(), a["size"].str(), a["stretch"].str(), a["rate"].str(),
                                     a["retime"].str(), &err))
                  return R::fail(err);
              iv_->read_frame = -1000;
              return R::done();
          });

    A.add({"io.output_remove", "Remove an output (it stops first).", Risk::Remove, {P("name", "string", "", true)}},
          [this](const json::Value& a) {
              if (!io_)
                  return R::fail(kNoHub);
              if (!io_->remove_output(a["name"].str()))
                  return R::fail("no output called " + a["name"].str());
              iv_->read_frame = -1000;
              return R::done();
          });

    // ------------------------------------------------- network cameras, PTZ
    A.add({"io.network",
           "Cameras and NDI sources found on the network (ONVIF, NDI, RTSP), and the network cameras added. "
           "Passwords are never given out, only whether one is set.",
           Risk::Read, {}},
          [this](const json::Value&) {
              if (!net_)
                  return R::fail(kNoNet);
              json::Value o = json::Value::object();
              o["searching"] = net_->searching();
              {
                  const NdiStatus ns = ndi_status();
                  json::Value& n = o["ndi"] = json::Value::object();
                  n["ok"] = ns.ok;
                  if (ns.ok)
                      n["version"] = ns.version;
                  else
                      n["why"] = ns.why;
              }
              json::Value& f = o["found"] = json::Value::array();
              for (const auto& x : net_->found())
                  f.push(source_json(x));
              json::Value& c = o["cameras"] = json::Value::array();
              for (const auto& x : net_->cams())
                  c.push(netcam_json(x, net_->has_password(x.id)));
              return R::done(std::move(o));
          });

    A.add({"io.discover", "Search the network for cameras and NDI sources now (it also happens every minute).",
           Risk::Change, {}},
          [this](const json::Value&) {
              if (!net_)
                  return R::fail(kNoNet);
              net_->scan_now();
              return R::done();
          });

    A.add({"io.netcam_add",
           "Add or change a network camera. Give a stream address (rtsp://, srt://, rtmp://, http(s)://, udp://, "
           "rtp://) or an ONVIF camera's device address (http://.../onvif/device_service) to ask it for one. A "
           "password can only be typed in the Inputs and outputs window; a changed camera keeps its saved one.",
           Risk::Change,
           {P("name", "string", "", true), P("url", "string", "stream address"),
            P("onvif", "string", "ONVIF device service address"), P("user", "string", "the camera's user name"),
            P("ptz", "string", "how its head is driven", false, ptz_kinds()),
            P("ptz_host", "string", "VISCA: the camera's address (the stream's host if left out)"),
            P("ptz_port", "integer", "VISCA port (the usual one if left out)")}},
          [this](const json::Value& a) {
              if (!net_)
                  return R::fail(kNoNet);
              NetCam c;
              c.name = a["name"].str();
              c.url = a["url"].str();
              c.onvif = a["onvif"].str();
              c.user = a["user"].str();
              c.ptz = a["ptz"].str().empty() ? std::string("none") : a["ptz"].str();
              c.ptz_host = a["ptz_host"].str();
              const std::int64_t port = a["ptz_port"].as_int(0);
              if (port < 0 || port > 65535)
                  return R::fail("ports run from 1 to 65535");
              c.ptz_port = std::uint16_t(port);
              std::string err;
              if (!net_->add_cam(c, {}, &err))
                  return R::fail(err);
              net_gen_ = 0;
              iv_->read_frame = -1000;
              json::Value o = json::Value::object();
              o["id"] = "net-" + device_id(c.name);
              return R::done(std::move(o));
          });

    A.add({"io.netcam_remove", "Remove a network camera (and its saved password).", Risk::Remove,
           {P("id", "string", "its id from io.network", true)}},
          [this](const json::Value& a) {
              if (!net_)
                  return R::fail(kNoNet);
              if (!net_->remove_cam(a["id"].str()))
                  return R::fail("no network camera " + a["id"].str());
              net_gen_ = 0;
              iv_->read_frame = -1000;
              return R::done();
          });

    auto cam_of = [](const json::Value& a, std::size_t& slot) -> std::string {
        const std::int64_t n = a["camera"].as_int(0);
        if (n < 1)
            return "cameras count from 1";
        slot = std::size_t(n - 1);
        return {};
    };
    A.add({"io.ptz",
           "Pan, tilt and zoom the camera on a camera source. Speeds run from -1 to 1 (pan: right is +, tilt: up "
           "is +, zoom: in is +); all 0 stops. With ms it stops by itself after that long.",
           Risk::OnAir,
           {P("camera", "integer", "camera source number, from 1", true), P("pan", "number", ""),
            P("tilt", "number", ""), P("zoom", "number", ""), P("ms", "integer", "stop after this long, up to 10000")}},
          [this, cam_of](const json::Value& a) {
              std::size_t slot = 0;
              std::string err = cam_of(a, slot);
              if (err.empty()) {
                  const double pan = a["pan"].as_number(0), tilt = a["tilt"].as_number(0), zoom = a["zoom"].as_number(0);
                  if (std::fabs(pan) > 1 || std::fabs(tilt) > 1 || std::fabs(zoom) > 1)
                      err = "speeds run from -1 to 1";
                  else
                      err = io_ptz(slot, 0, pan, tilt, zoom, int(std::clamp<std::int64_t>(a["ms"].as_int(0), 0, 10000)));
              }
              return err.empty() ? R::done() : R::fail(err);
          });

    A.add({"io.ptz_preset", "Send the camera on a camera source to a preset, or save where it points as one.",
           Risk::OnAir,
           {P("camera", "integer", "camera source number, from 1", true), P("preset", "integer", "1-100", true),
            P("save", "boolean", "true to save instead of going there")}},
          [this, cam_of](const json::Value& a) {
              std::size_t slot = 0;
              std::string err = cam_of(a, slot);
              const std::int64_t n = a["preset"].as_int(0);
              if (err.empty() && (n < 1 || n > 100))
                  err = "presets run from 1 to 100";
              if (err.empty())
                  err = io_ptz(slot, 1, double(n), a["save"].as_bool() ? 1 : 0);
              return err.empty() ? R::done() : R::fail(err);
          });

    A.add({"io.ptz_home", "Send the camera on a camera source to its home position.", Risk::OnAir,
           {P("camera", "integer", "camera source number, from 1", true)}},
          [this, cam_of](const json::Value& a) {
              std::size_t slot = 0;
              std::string err = cam_of(a, slot);
              if (err.empty())
                  err = io_ptz(slot, 2);
              return err.empty() ? R::done() : R::fail(err);
          });
}

} // namespace playplay::console
