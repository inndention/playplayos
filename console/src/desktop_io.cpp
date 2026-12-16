// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The Inputs and outputs window and the io.* actions: which camera feeds
// each camera source, which control surfaces are kept for bindings, what
// each button or knob does, and where program is streamed or recorded.
// Bindings run on the console thread, through the same actions an
// operator's click uses, so a surface can do nothing a script couldn't.
#include "desktop_parts.hpp"

#include <algorithm>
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

} // namespace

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
    v.learning = io_->learning();
    v.learned = io_->learned();
}

std::string Desktop::io_bind(const std::string& trigger, const std::string& action, const std::string& args,
                             const std::string& label) {
    if (!io_)
        return kNoHub;
    const auto spec = act_->spec(action);
    if (!spec)
        return "there is no action called " + action;
    if (spec->risk == Risk::Remove)
        return action + " removes things, so a button can't run it";
    if (action.rfind("io.", 0) == 0 && action != "io.camera_assign" && action != "io.output_set")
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
    const auto fired = io_->take_fired();
    if (fired.empty())
        return;
    const auto binds = io_->bindings();
    for (const TriggerEvent& e : fired) {
        const auto b = std::find_if(binds.begin(), binds.end(), [&](const Binding& x) { return x.trigger == e.trigger; });
        if (b == binds.end())
            continue;
        const auto spec = act_->spec(b->action);
        if (!spec || spec->risk == Risk::Remove) {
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

void Desktop::io_click(std::uint32_t what) {
    if (!io_)
        return;
    refresh_io_view();
    const IoView& v = *iv_;
    std::string err;
    if (what < 4) {
        io_tab_ = what;
        io_status_.clear();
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
    } else if (what >= 500) {
        const std::size_t i = (what - 500) / 4;
        if (i >= v.outputs.size())
            return;
        const OutputConfig& c = v.outputs[i].cfg;
        if ((what - 500) % 4 == 0)
            io_status_ = io_->set_output(c.name, !c.on, &err) ? c.name + (c.on ? " stopped" : " started") : err;
        else if (io_->remove_output(c.name))
            io_status_ = "Removed " + c.name;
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
            P("on", "boolean", "start it now")}},
          [this](const json::Value& a) {
              if (!io_)
                  return R::fail(kNoHub);
              OutputConfig c;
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

    A.add({"io.output_remove", "Remove an output (it stops first).", Risk::Remove, {P("name", "string", "", true)}},
          [this](const json::Value& a) {
              if (!io_)
                  return R::fail(kNoHub);
              if (!io_->remove_output(a["name"].str()))
                  return R::fail("no output called " + a["name"].str());
              iv_->read_frame = -1000;
              return R::done();
          });
}

} // namespace playplay::console
