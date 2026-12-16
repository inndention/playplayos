// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// pp, the command line: finding the action a command means, turning words
// into its arguments, and the assistant's cards as text.
#include "../console/src/pp_lib.hpp"
#include "check.hpp"

#include <string>
#include <vector>

namespace json = playplay::json;
namespace pp = playplay::pp;

namespace {

bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

const char* kCatalog = R"([
  {"name":"switcher.preview","help":"","risk":"change","input_schema":{"type":"object",
    "properties":{"source":{}},"required":["source"]}},
  {"name":"schedule.hour","help":"","risk":"read","input_schema":{"type":"object",
    "properties":{"day":{"type":"string","enum":["monday"]},"hour":{"type":"integer"}},"required":["day","hour"]}},
  {"name":"io.ptz_home","help":"","risk":"change","input_schema":{"type":"object",
    "properties":{"camera":{"type":"string"},"speed":{"type":"number"},"fast":{"type":"boolean"},
    "presets":{"type":"array"},"args":{"type":"object"}}}},
  {"name":"cg.take_out","help":"","risk":"on-air","input_schema":{"type":"object","properties":{}}}
])";

} // namespace

int main() {
    const json::Value cat = *json::parse(kCatalog);
    std::size_t used = 0;
    CHECK(pp::resolve({"switcher.preview", "2"}, cat, used) == "switcher.preview" && used == 1);
    CHECK(pp::resolve({"switcher", "preview", "2"}, cat, used) == "switcher.preview" && used == 2);
    CHECK(pp::resolve({"io", "ptz-home"}, cat, used) == "io.ptz_home" && used == 2);
    CHECK(pp::resolve({"nothing", "here"}, cat, used).empty() && used == 0);
    CHECK(pp::resolve({}, cat, used).empty());

    json::Value args;
    std::string err;
    // Bare values fill the required parameters in order; "any" keeps numbers numbers.
    CHECK(pp::parse_args({"2"}, *pp::find_action(cat, "switcher.preview"), args, err));
    CHECK(args["source"].is_number() && args["source"].as_int() == 2);
    CHECK(pp::parse_args({"CAM 1"}, *pp::find_action(cat, "switcher.preview"), args, err));
    CHECK(args["source"].str() == "CAM 1");
    CHECK(pp::parse_args({"monday", "18"}, *pp::find_action(cat, "schedule.hour"), args, err));
    CHECK(args["day"].str() == "monday" && args["hour"].as_int() == 18);
    CHECK(pp::parse_args({"hour=7", "day=monday"}, *pp::find_action(cat, "schedule.hour"), args, err));
    CHECK(args["hour"].as_int() == 7);
    CHECK(!pp::parse_args({"monday", "seven"}, *pp::find_action(cat, "schedule.hour"), args, err));
    CHECK(has(err, "hour"));
    CHECK(!pp::parse_args({"monday"}, *pp::find_action(cat, "schedule.hour"), args, err));
    CHECK(has(err, "missing hour"));
    CHECK(!pp::parse_args({"monday", "1", "extra"}, *pp::find_action(cat, "schedule.hour"), args, err));
    CHECK(pp::parse_args({R"({"day":"monday","hour":3})"}, *pp::find_action(cat, "schedule.hour"), args, err));
    CHECK(args["hour"].as_int() == 3);
    CHECK(!pp::parse_args({"{nope"}, *pp::find_action(cat, "schedule.hour"), args, err));
    const json::Value& ptz = *pp::find_action(cat, "io.ptz_home");
    CHECK(pp::parse_args({"camera=a b", "speed=0.5", "fast=yes", "presets=1,2,x", R"(args={"k":1})"}, ptz, args, err));
    CHECK(args["camera"].str() == "a b" && args["speed"].as_number() == 0.5 && args["fast"].as_bool());
    CHECK(args["presets"].size() == 3 && args["presets"].items()[0].as_int() == 1 &&
          args["presets"].items()[2].str() == "x");
    CHECK(args["args"]["k"].as_int() == 1);
    CHECK(!pp::parse_args({"fast=maybe"}, ptz, args, err));
    CHECK(!pp::parse_args({"args=[1]"}, ptz, args, err));
    CHECK(pp::parse_args({}, *pp::find_action(cat, "cg.take_out"), args, err) && args.is_object() && !args.size());

    CHECK(pp::bar(0.5, 10) == "[#####.....]");
    CHECK(pp::bar(2, 4) == "[####]");

    // Cards as text.
    const json::Value sched = *json::parse(R"({"kind":"schedule","title":"Monday 18:00","date":"2026-12-14",
        "recipe":"news","gap_ms":4000,"rows":[{"at":"18:00:00","length":"00:00:30","title":"Station ID"}],
        "warnings":["one spot is missing"]})");
    std::string t = pp::card_text(sched, 60);
    CHECK(has(t, "Monday 18:00") && has(t, "Station ID") && has(t, "4 s not filled") && has(t, "! one spot"));
    for (std::size_t at = 0, nl; (nl = t.find('\n', at)) != std::string::npos; at = nl + 1)
        CHECK(nl - at <= 60); // no line wider than asked
    const json::Value week = *json::parse(R"({"kind":"week","title":"The week","monday":"2026-12-14",
        "days":[{"hours":["news","news",""]},{"hours":["movies"]}]})");
    t = pp::card_text(week);
    CHECK(has(t, "Mon  AA.") && has(t, "Tue  B") && has(t, "A = news") && has(t, "B = movies"));
    const json::Value tr = *json::parse(R"({"kind":"transfers","title":"Transfers",
        "items":[{"what":"promo.mxf","done":50,"total":100,"state":"copying"}]})");
    t = pp::card_text(tr);
    CHECK(has(t, "[##########..........] 50%") && has(t, "promo.mxf"));
    CHECK(has(pp::card_text(*json::parse(R"({"kind":"render","title":"Render jobs","items":[]})")), "No render jobs"));
    CHECK(has(pp::card_text(*json::parse(R"({"kind":"preview","title":"Program","showing":"BARS",
        "program":"BARS","preview":"CAM 1","cg":"Storm","cg_phase":"on"})")), "CG Storm (on)"));
    CHECK(has(pp::card_text(*json::parse(R"({"kind":"graphic","title":"G","name":"Storm","phase":"off",
        "graphic":{"elements":[{},{}]}})")), "2 elements"));

    CHECK_DONE();
}
