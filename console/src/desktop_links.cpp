// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Linked boxes in the console: the link book, the server other boxes call,
// calls to other boxes on a worker thread, the Settings controls and the
// links.* actions. Linking, levels and forgetting a box are only in
// Settings; actions can look at links and use them, never change them.
#include "playplay/console/desktop.hpp"
#include "playplay/console/links.hpp"

#include "desktop_parts.hpp"

#include <unistd.h>

#include <algorithm>
#include <cctype>

namespace playplay::console {

using R = ActionResult;
using namespace desk;

namespace {

ActionParam P(std::string name, std::string type, std::string help, bool required = false,
              std::vector<std::string> choices = {}) {
    return ActionParam{std::move(name), std::move(type), std::move(help), required, std::move(choices)};
}

} // namespace

std::string Desktop::box_name() const {
    std::string name;
    const std::string mc = mesh_conf();
    if (!mc.empty())
        name = conf_value(mc, "name", true);
    if (name.empty()) {
        char host[256] = {};
        if (::gethostname(host, sizeof host - 1) == 0)
            name = host;
    }
    for (char& c : name) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (!(std::isalnum(u) || c == ' ' || c == '.' || c == '-' || c == '_'))
            c = '-';
    }
    while (!name.empty() && name.front() == ' ')
        name.erase(name.begin());
    if (name.size() > 40)
        name.resize(40);
    while (!name.empty() && name.back() == ' ')
        name.pop_back();
    return name.empty() ? std::string("PlayPlay") : name;
}

void Desktop::links_setup() {
    link_book_ = std::make_unique<LinkBook>(cfg_.state_dir.empty() ? std::string() : cfg_.state_dir + "/links.secret");
    std::string why;
    if (!link_book_->load(&why))
        alert("warning", "Linked boxes: " + why, "links");
    link_client_ = std::make_unique<LinkClient>(*link_book_, box_name());
    link_jobs_ = std::make_unique<LinkJobs>(*link_client_);
    register_link_actions();
}

void Desktop::links_tick(std::int64_t now_ms) {
    if (!link_jobs_)
        return;
    for (LinkJobs::Done& d : link_jobs_->take_done()) {
        if (d.kind == "pair") {
            if (d.id == link_pair_job_) {
                link_pair_job_ = 0;
                sv_->status = d.result.ok ? "Linked to " + d.box + ". It decides what this box may do there."
                                          : "Couldn't link: " + d.result.error;
                sv_->read_frame = -1000;
            }
            if (d.result.ok)
                alert("info", "This box can now use " + d.box + ".", "links");
            continue;
        }
        if (mv_still_done(d.id, d.result))
            continue; // a multiviewer tile's still, not anyone's call
        if (share_done(d.id, d.result, d.sent_ms, d.answered_ms))
            continue; // the mirrored or copied channel, not anyone's call
        json::Value e = json::Value::object();
        e["job"] = std::int64_t(d.id);
        e["box"] = d.box;
        e["action"] = d.action;
        e["ok"] = d.result.ok;
        if (d.result.ok)
            e["result"] = d.result.value;
        else
            e["error"] = d.result.error;
        act_->emit("links.reply", std::move(e));
    }
    if (now_ms < link_next_ms_)
        return;
    link_next_ms_ = now_ms + 1000;
    const std::string me = box_name();
    link_client_->set_name(me);
    const bool want = set_.link_server && !cfg_.state_dir.empty();
    if (link_server_ && (!want || link_listening_ != set_.link_listen)) {
        link_server_->stop();
        link_server_.reset();
        link_listening_.clear();
    }
    if (!want) {
        link_failed_ = false;
        link_error_.clear();
    } else if (!link_server_ && !(link_failed_ && link_listening_ == set_.link_listen)) {
        LinkServer::Options o;
        o.listen = set_.link_listen;
        auto s = std::make_unique<LinkServer>(*link_book_, *act_, me, o);
        std::string why;
        link_listening_ = set_.link_listen;
        if (s->start(&why)) {
            link_server_ = std::move(s);
            link_failed_ = false;
            link_error_.clear();
        } else {
            link_failed_ = true;
            link_error_ = why;
            alert("warning", "Box links couldn't start: " + why, "links");
        }
    }
    if (link_server_) {
        link_server_->set_name(me);
        for (const LinkServer::Note& n : link_server_->take_notes())
            alert(n.level, n.text, "links");
    }
}

void Desktop::link_pair_from_fields() {
    std::string& addr = fields_[std::size_t(LinkAddress)];
    std::string& code = fields_[std::size_t(LinkCode)];
    std::string a = addr;
    a.erase(std::remove(a.begin(), a.end(), ' '), a.end());
    if (!a.empty() && a.find(':') == std::string::npos)
        a += ":8092";
    if (!link_address_ok(a)) {
        sv_->status = "Type the other box's address first, like 192.0.2.10 (its Settings shows it).";
        return;
    }
    if (normal_pair_code(code).empty()) {
        sv_->status = "Type the 16-letter pairing code the other box shows.";
        return;
    }
    if (link_pair_job_) {
        sv_->status = "Still linking; give it a moment.";
        return;
    }
    link_pair_job_ = link_jobs_->pair(a, code);
    code.clear(); // a code is one use; never keep it on screen
    edited_[std::size_t(LinkCode)] = false;
    addr = a;
    focus_field_ = -1;
    sv_->status = link_pair_job_ ? "Linking to " + a + "..." : "Too much is waiting; try again in a moment.";
}

void Desktop::link_click(std::uint32_t what) {
    if (!link_book_)
        return;
    if (what == 39) {
        if (!link_server_) {
            sv_->status = set_.link_server ? "Box links haven't started yet: " + link_error_
                                           : "Turn box links on first, then show the code.";
            return;
        }
        link_server_->open_pairing();
        sv_->status = "Type this box's address and the code on the other box within two minutes. It works once.";
        return;
    }
    if (what == 40) {
        link_pair_from_fields();
        return;
    }
    std::string why;
    if (what >= 1000 && what < 1200) {
        const auto peers = link_book_->peers();
        const std::size_t i = (what - 1000) / 2;
        if (i >= peers.size())
            return;
        const LinkPeer& p = peers[i];
        if ((what - 1000) % 2 == 0) {
            const LinkLevel next = p.level == LinkLevel::Watch ? LinkLevel::Run
                                   : p.level == LinkLevel::Run ? LinkLevel::Air
                                                               : LinkLevel::Watch;
            if (link_book_->set_level(p.name, next, &why))
                sv_->status = p.name + (next == LinkLevel::Watch ? " can now only watch this box."
                                        : next == LinkLevel::Run ? " can now change things here that aren't on air."
                                                                 : " can now change what this box puts on air.");
            else
                sv_->status = "Couldn't change it: " + why;
        } else if (link_book_->forget_peer(p.name, &why)) {
            sv_->status = p.name + " can't use this box any more.";
        } else {
            sv_->status = "Couldn't forget it: " + why;
        }
        return;
    }
    if (what >= 1200 && what < 1300) {
        const auto targets = link_book_->targets();
        const std::size_t i = what - 1200;
        if (i >= targets.size())
            return;
        sv_->status = link_book_->forget_target(targets[i].name, &why)
                          ? "This box forgot " + targets[i].name + "."
                          : "Couldn't forget it: " + why;
    }
}

void Desktop::register_link_actions() {
    act_->add({"links.list",
               "Linked PlayPlay boxes: this box's name, whether others can link to it, the boxes that can use "
               "this one (and what they may do), and the boxes this one can use.",
               Risk::Read,
               {},
               false},
              [this](const json::Value&) {
                  json::Value o = json::Value::object();
                  o["name"] = box_name();
                  json::Value srv = json::Value::object();
                  srv["on"] = set_.link_server;
                  srv["running"] = bool(link_server_);
                  srv["listen"] = set_.link_listen;
                  if (!link_error_.empty())
                      srv["error"] = link_error_;
                  srv["pairing"] = link_server_ && !link_server_->pairing_code().empty();
                  o["server"] = std::move(srv);
                  json::Value peers = json::Value::array();
                  for (const LinkPeer& p : link_book_->peers()) {
                      json::Value e = json::Value::object();
                      e["name"] = p.name;
                      e["level"] = to_string(p.level);
                      peers.push(std::move(e));
                  }
                  o["can_use_this_box"] = std::move(peers);
                  json::Value targets = json::Value::array();
                  for (const LinkTarget& t : link_book_->targets()) {
                      json::Value e = json::Value::object();
                      e["name"] = t.name;
                      e["address"] = t.address;
                      targets.push(std::move(e));
                  }
                  o["this_box_can_use"] = std::move(targets);
                  return R::done(std::move(o));
              });
    auto start = [this](const json::Value& a, bool read_only) {
        const std::string box = a["box"].str(), action = a["action"].str();
        LinkTarget t;
        if (!link_book_->find_target(box, t))
            return R::fail("this box isn't linked to one called " + box + " (links.list shows the ones it is)");
        if (action.rfind("links.", 0) == 0)
            return R::fail("links are only changed in Settings on each box");
        const json::Value* args = a.find("args");
        const std::uint64_t job = link_jobs_->call(box, action, args ? *args : json::Value::object(), read_only);
        if (!job)
            return R::fail("too many calls to other boxes are waiting; try again in a moment");
        json::Value o = json::Value::object();
        o["job"] = std::int64_t(job);
        o["state"] = "waiting";
        o["then"] = "links.result with this job, or the links.reply event, gives the answer";
        return R::done(std::move(o));
    };
    act_->add({"links.read",
               "Runs a looking-only action on a linked box (the other box refuses anything that changes things). "
               "Answers with a job; links.result gives what the other box said.",
               Risk::Read,
               {P("box", "string", "the linked box's name (links.list)", true),
                P("action", "string", "the action to run there, like playout.status", true),
                P("args", "object", "its arguments")},
               false},
              [start](const json::Value& a) { return start(a, true); });
    act_->add({"links.call",
               "Runs an action on a linked box, within what that box allows this one (watch, run or air). Can "
               "change what the other box puts on air. Answers with a job; links.result gives the answer.",
               Risk::OnAir,
               {P("box", "string", "the linked box's name (links.list)", true),
                P("action", "string", "the action to run there", true),
                P("args", "object", "its arguments")},
               false},
              [start](const json::Value& a) { return start(a, false); });
    act_->add({"links.result",
               "What a call to a linked box came to: waiting, running, or done with its result or error.",
               Risk::Read,
               {P("job", "integer", "the job links.read or links.call gave", true)},
               false},
              [this](const json::Value& a) {
                  return R::done(link_jobs_->status(std::uint64_t(std::max<std::int64_t>(0, a["job"].as_int()))));
              });
}

} // namespace playplay::console
