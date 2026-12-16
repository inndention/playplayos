// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The station ledger, karend (No Humans TV phase 3): the frame-keyed event
// log, ad traffic collisions, duplicate shifts, the incident tagger and the
// temperature poller, all on a made-up clock and a made-up /sys.
#include "check.hpp"
#include "playplay/show/ledger.hpp"

#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>

using namespace playplay;
using namespace playplay::show;
namespace fs = std::filesystem;

namespace {

std::int64_t g_now = 0;

std::int64_t utc_ms(int y, int mo, int d, int h, int mi, int s) {
    std::tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = s;
    return std::int64_t(::timegm(&tm)) * 1000;
}

std::vector<std::string> lines_of(const std::string& path) {
    std::vector<std::string> out;
    std::ifstream f(path);
    std::string l;
    while (std::getline(f, l))
        if (!l.empty())
            out.push_back(l);
    return out;
}

int count_type(const std::string& path, const std::string& type) {
    int n = 0;
    for (const auto& l : lines_of(path))
        if (const auto v = json::parse(l); v && (*v)["type"].str() == type)
            ++n;
    return n;
}

void write(const std::string& p, const std::string& text) {
    fs::create_directories(fs::path(p).parent_path());
    std::ofstream(p) << text;
}

json::Value obj(std::initializer_list<std::pair<const char*, json::Value>> kv) {
    json::Value o = json::Value::object();
    for (const auto& [k, v] : kv)
        o[k] = v;
    return o;
}

} // namespace

int main() {
    ::setenv("TZ", "UTC", 1);
    ::tzset();
    char tmpl[] = "/tmp/pp-ledger-XXXXXX";
    const std::string root = ::mkdtemp(tmpl);
    const std::string archive = root + "/archive";
    g_now = utc_ms(2026, 12, 16, 20, 0, 0);
    const std::string day = "2026-12-16";
    const std::int64_t f0 = std::int64_t(20) * 3600 * 60; // 8 PM at 60 fps

    Ledger::Options o;
    o.archive = archive;
    o.fps = 60;
    o.now_ms = [] { return g_now; };
    {
        Ledger bad;
        Ledger::Options b = o;
        b.fps = 25;
        std::string err;
        CHECK(!bad.open(b, &err) && !err.empty());
    }
    Ledger led;
    std::string err;
    CHECK(led.open(o, &err));
    CHECK(led.is_open());
    CHECK(led.date() == day);
    CHECK_EQ(led.frame_now(), f0);
    CHECK(fs::exists(archive + "/karen_ledger.db"));
    const std::string events = led.events_path(day);

    // The event log: one JSON line per event, frame_index first.
    CHECK(!led.log("cam dropout", json::Value::object(), "operator", -1, &err));
    LedgerEvent ev;
    CHECK(led.log("CAM_DROPOUT", obj({{"cam", "CAM_3_WIDE"}}), "operator", -1, &err, &ev));
    CHECK_EQ(ev.frame, f0);
    CHECK(ev.utc == "2026-12-16T20:00:00.000Z");
    {
        const auto l = lines_of(events);
        CHECK_EQ(l.size(), 1u);
        CHECK(l[0].rfind("{\"frame_index\":", 0) == 0);
        const auto v = json::parse(l[0]);
        CHECK(v && (*v)["type"].str() == "CAM_DROPOUT" && (*v)["data"]["cam"].str() == "CAM_3_WIDE");
    }
    // Camera 1 dropping out is no incident; camera 3 is.
    CHECK(led.log("CAM_DROPOUT", obj({{"cam", "CAM_1_WIDE"}}), "operator"));
    g_now += 12500;
    CHECK(led.log("CAM_RESTORE", obj({{"cam", "CAM_1_WIDE"}}), "operator"));
    CHECK(led.incidents(day).empty());
    CHECK(led.log("CAM_RESTORE", obj({{"cam", "CAM_3_WIDE"}}), "operator"));
    {
        const auto inc = led.incidents(day, "CAM_3_ABANDONED");
        CHECK_EQ(inc.size(), 1u);
        if (!inc.empty()) {
            CHECK_EQ(inc[0].start_frame, f0);
            CHECK_EQ(inc[0].end_frame, f0 + 750);
            CHECK(inc[0].id == day + "-CAM_3_ABANDONED-" + std::to_string(f0));
            CHECK(inc[0].status == "PENDING");
            CHECK(inc[0].summary.find("12.5 s") != std::string::npos);
            const json::Value j = incident_to_json(inc[0], 60);
            CHECK(j["start_seconds"].as_number() == 72000.0);
            CHECK(j["end_seconds"].as_number() == 72012.5);
            CHECK(j["spinoff_assigned"].is_null());
        }
    }

    // Ad traffic: no lock, overlaps found after the write.
    const std::int64_t brk = f0 + 60 * 60;
    AdSlot a1;
    a1.air_date = day;
    a1.break_number = 2;
    a1.sponsor = "Acme Mattress";
    a1.sales_rep = "Artie";
    a1.start_frame = brk;
    std::vector<std::int64_t> hit;
    CHECK(led.book_ad(a1, "agent:artie", &hit, &err));
    CHECK(hit.empty());
    AdSlot a2 = a1;
    a2.sponsor = "Zip Loans";
    a2.sales_rep = "Lena";
    a2.start_frame = brk + 600; // ten seconds in
    CHECK(led.book_ad(a2, "agent:lena", &hit, &err));
    CHECK_EQ(hit.size(), 1u);
    AdSlot a3 = a1;
    a3.sponsor = "Gutter Pros";
    a3.sales_rep = "Nia";
    a3.start_frame = brk + 1800; // after Acme ends and Zip... overlaps Zip
    hit.clear();
    CHECK(led.book_ad(a3, "agent:nia", &hit, &err));
    CHECK_EQ(hit.size(), 1u); // Zip runs to brk + 2400
    AdSlot a4 = a1;
    a4.sponsor = "Late Night Tacos";
    a4.sales_rep = "Rosie";
    a4.start_frame = brk + 3600; // after everything
    hit.clear();
    CHECK(led.book_ad(a4, "agent:rosie", &hit, &err));
    CHECK(hit.empty());
    AdSlot bad = a1;
    bad.sponsor.clear();
    CHECK(!led.book_ad(bad, "x", nullptr, &err));
    CHECK_EQ(led.ads(day).size(), 4u);
    CHECK(led.ads(day)[0].booked_by == "agent:artie");
    {
        const auto inc = led.incidents(day, "SLOT_COLLISION");
        CHECK_EQ(inc.size(), 2u);
        if (inc.size() == 2) {
            CHECK_EQ(inc[0].start_frame, brk + 600);
            CHECK_EQ(inc[0].end_frame, brk + 1800);
            CHECK_EQ(inc[0].cast.size(), 2u);
            CHECK(inc[0].cast[0] == "Artie" && inc[0].cast[1] == "Lena");
            CHECK(inc[0].summary == "Break 2 double-booked: Acme Mattress (Artie) and Zip Loans (Lena)");
            CHECK_EQ(inc[1].start_frame, brk + 1800);
            CHECK_EQ(inc[1].end_frame, brk + 2400);
        }
    }
    // Two ads with no air time collide when they share a place in the break.
    {
        AdSlot u1;
        u1.air_date = "2026-12-17";
        u1.break_number = 1;
        u1.sponsor = "A";
        u1.sales_rep = "Artie";
        AdSlot u2 = u1;
        u2.sponsor = "B";
        u2.sales_rep = "Nia";
        AdSlot u3 = u1;
        u3.sponsor = "C";
        u3.position = 2;
        hit.clear();
        CHECK(led.book_ad(u1, "x", &hit, &err) && hit.empty());
        CHECK(led.book_ad(u2, "x", &hit, &err) && hit.size() == 1);
        hit.clear();
        CHECK(led.book_ad(u3, "x", &hit, &err) && hit.empty());
        // The incident is filed under the day the ads air.
        CHECK_EQ(led.incidents("2026-12-17", "SLOT_COLLISION").size(), 1u);
    }
    CHECK_EQ(count_type(events, "SLOT_COLLISION"), 3);
    CHECK_EQ(count_type(events, "AD_BOOKED"), 7);

    // Shifts: intern_17 in two places at once.
    std::int64_t s1 = 0, s2 = 0;
    std::vector<Shift> also;
    CHECK(led.clock_in("intern_17", "STUDIO_BOOTH", "operator", &s1, &also, &err));
    CHECK(also.empty());
    CHECK(led.clock_in("intern_17", "DOWN_THE_DIAL_RADIO", "operator", &s2, &also, &err));
    CHECK_EQ(also.size(), 1u);
    CHECK(!also.empty() && also[0].location == "STUDIO_BOOTH");
    CHECK_EQ(count_type(events, "DUPLICATE_PRESENCE"), 1);
    CHECK_EQ(led.shifts(true).size(), 2u);
    CHECK(led.clock_out(s1, "operator", &err));
    CHECK(!led.clock_out(s1, "operator", &err));
    CHECK_EQ(led.shifts(true).size(), 1u);
    CHECK(!led.shifts(false).empty() && !led.shifts(false).back().out_utc.empty());
    {
        const auto c = led.counts();
        CHECK_EQ(c.collisions, 3); // all three were logged today, one for ads airing tomorrow
        CHECK_EQ(c.duplicates, 1);
        CHECK_EQ(c.active_shifts, 1);
        CHECK_EQ(c.ads, 4);
    }

    // The rest of the tags.
    g_now += 60000;
    const std::int64_t f1 = led.frame_now();
    CHECK(led.log("CALLER_HANGUP", obj({{"caller", "Darlene"}, {"reason", "on hold too long"}}), "operator"));
    CHECK(led.log("TALKBACK", obj({{"speaker", "Mara"}, {"level_db", -12.0}}), "operator"));
    CHECK(led.incidents(day, "TALKBACK_DISTRESS").empty());
    CHECK(led.log("TALKBACK", obj({{"speaker", "Mara"}, {"level_db", -1.0}}), "operator"));
    g_now += 8000;
    CHECK(led.log("TALKBACK", obj({{"speaker", "Keith"}, {"distress", true}}), "operator"));
    g_now += 60000;
    CHECK(led.log("TALKBACK", obj({{"speaker", "Jo"}, {"distress", true}}), "operator"));
    CHECK(led.log("TAKE", obj({{"line_id", "cold_open_3"}, {"character", "gary"}}), "agent:director"));
    g_now += 4000;
    CHECK(led.log("TAKE", obj({{"line_id", "cold_open_3"}, {"character", "gary"}, {"requested_by", "vixen"}}),
                  "agent:director"));
    g_now += 4000;
    CHECK(led.log("TAKE", obj({{"line_id", "cold_open_3"}, {"character", "gary"}}), "agent:director"));
    CHECK(led.log("BUDGET_SPEND", obj({{"cents", 30}, {"item", "coffee"}}), "agent:karen"));
    CHECK(led.incidents(day, "BUDGET_OVERRUN").empty());
    CHECK(led.log("BUDGET_SPEND", obj({{"cents", 13}, {"item", "a stapler"}}), "agent:karen"));
    CHECK(led.log("BUDGET_SPEND", obj({{"cents", 13}}), "agent:karen"));
    {
        const auto h = led.incidents(day, "CALLER_HANGUP");
        CHECK_EQ(h.size(), 1u);
        if (!h.empty()) {
            CHECK_EQ(h[0].start_frame, f1 - 600);
            CHECK_EQ(h[0].end_frame, f1 + 120);
            CHECK(h[0].summary == "Caller Darlene hung up (on hold too long)");
        }
        const auto t = led.incidents(day, "TALKBACK_DISTRESS");
        CHECK_EQ(t.size(), 2u); // Mara and Keith 8 s apart join; Jo a minute on is new
        if (t.size() == 2) {
            CHECK_EQ(t[0].start_frame, f1 - 300);
            CHECK_EQ(t[0].end_frame, f1 + 480 + 300);
            CHECK_EQ(t[0].cast.size(), 2u);
            CHECK(t[1].cast.size() == 1 && t[1].cast[0] == "Jo");
        }
        const auto k = led.incidents(day, "SECOND_TAKE_REQUEST");
        CHECK_EQ(k.size(), 1u);
        if (!k.empty()) {
            CHECK(k[0].summary == "Line cold_open_3 needed 3 takes");
            CHECK(k[0].cast.size() == 2 && k[0].cast[1] == "vixen");
            CHECK_EQ(k[0].end_frame - k[0].start_frame, 8 * 60 + 300);
        }
        const auto b = led.incidents(day, "BUDGET_OVERRUN");
        CHECK_EQ(b.size(), 1u);
        if (!b.empty())
            CHECK(b[0].summary.find("Spent 43") == 0 && b[0].summary.find("a stapler") != std::string::npos);
    }
    const auto all = led.incidents(day);
    CHECK_EQ(all.size(), 8u);

    // Status and spin-off survive retagging, and retagging changes nothing.
    const std::string first = all[0].id;
    CHECK(led.set_incident(first, "CLIPPED", "the_morning_after_show", &err));
    CHECK(!led.set_incident("nope", "CLIPPED", "", &err));
    CHECK(led.retag(day) > 0);
    {
        const auto again = led.incidents(day);
        CHECK_EQ(again.size(), all.size());
        bool same = again.size() == all.size();
        for (std::size_t i = 0; same && i < all.size(); ++i)
            same = again[i].id == all[i].id && again[i].end_frame == all[i].end_frame &&
                   again[i].summary == all[i].summary;
        CHECK(same);
        const auto one = led.incident(first);
        CHECK(one && one->status == "CLIPPED" && one->spinoff == "the_morning_after_show");
    }

    // Someone else appends to the log: the tagger picks it up.
    {
        std::ofstream f(events, std::ios::app);
        f << R"({"frame_index":)" << (f0 + 9000)
          << R"(,"utc":"2026-12-16T20:02:30.000Z","type":"CALLER_HANGUP","who":"phone","data":{"caller":"Ed"}})"
          << "\n"
          << R"({"frame_index":1,"utc":"x","type":"CALLER_HA)"; // half a line, still being written
    }
    CHECK_EQ(led.tail(), 1);
    CHECK_EQ(led.incidents(day, "CALLER_HANGUP").size(), 2u);
    {
        std::ofstream f(events, std::ios::app);
        f << R"(NGUP","who":"phone","data":{"caller":"Flo"}})" << "\n";
    }
    CHECK_EQ(led.tail(), 1);
    CHECK_EQ(led.incidents(day, "CALLER_HANGUP").size(), 3u);

    // A second ledger on the same archive reads the same incidents back.
    {
        Ledger again;
        CHECK(again.open(o, &err));
        CHECK_EQ(again.incidents(day).size(), led.incidents(day).size());
        CHECK_EQ(again.counts().events, led.counts().events);
    }

    // Sensors from a made-up /sys and /proc.
    const std::string sys = root + "/sys", proc = root + "/proc";
    write(sys + "/class/thermal/thermal_zone0/type", "acpitz\n");
    write(sys + "/class/thermal/thermal_zone0/temp", "40000\n");
    write(sys + "/class/thermal/thermal_zone1/type", "x86_pkg_temp\n");
    write(sys + "/class/thermal/thermal_zone1/temp", "88000\n");
    write(sys + "/class/hwmon/hwmon0/name", "amdgpu\n");
    write(sys + "/class/hwmon/hwmon0/temp1_input", "76000\n");
    write(proc + "/loadavg", "1.00 0.50 0.25 1/100 999\n");
    write(proc + "/stat", "cpu  1 2 3\ncpu0 1 2 3\ncpu1 1 2 3\ncpu2 1 2 3\ncpu3 1 2 3\nintr 5\n");
    Telemetry t = read_telemetry(sys, proc);
    CHECK(t.cpu_c == 88.0);
    CHECK(t.gpu_c == 76.0);
    CHECK(t.load1 == 1.0);
    CHECK_EQ(t.cpus, 4);
    CHECK(forecast_for(40) == "MILD" && forecast_for(81) == "THROTTLING" && forecast_for(-1) == "UNKNOWN");
    {
        const Telemetry none = read_telemetry(root + "/nothing", root + "/nothing");
        CHECK(none.cpu_c < 0 && none.gpu_c < 0);
        CHECK_EQ(none.cpus, 1);
    }
    const int warn0 = count_type(events, "HARDWARE_WARNING");
    led.telemetry(t);
    CHECK_EQ(count_type(events, "HARDWARE_WARNING"), warn0 + 1);
    g_now += 30000;
    led.telemetry(t);
    CHECK_EQ(count_type(events, "HARDWARE_WARNING"), warn0 + 1); // once a minute at most
    g_now += 31000;
    led.telemetry(t);
    CHECK_EQ(count_type(events, "HARDWARE_WARNING"), warn0 + 2);
    Telemetry cool = t;
    cool.cpu_c = 50;
    cool.gpu_c = 45;
    g_now += 61000;
    led.telemetry(cool);
    CHECK_EQ(count_type(events, "HARDWARE_WARNING"), warn0 + 2);
    Telemetry busy = cool;
    busy.load1 = 3.9;
    led.telemetry(busy);
    CHECK_EQ(count_type(events, "HARDWARE_WARNING"), warn0 + 3);
    led.telemetry(t);
    CHECK(led.weather()["forecast"].str() == "THROTTLING");
    CHECK(led.weather()["cpu_c"].as_number() == 88.0);

    // Gary throws to the weather: the real temperatures go in the log.
    CHECK(led.log("THROW_TO_WEATHER", obj({{"by", "gary"}}), "agent:director"));
    {
        const auto l = lines_of(events);
        const auto last = json::parse(l.back());
        CHECK(last && (*last)["type"].str() == "WEATHER_TELEMETRY");
        CHECK(last && (*last)["data"]["cpu_c"].as_number() == 88.0);
        CHECK(last && (*last)["data"]["forecast"].str() == "THROTTLING");
        CHECK(last && (*last)["who"].str() == "karend");
    }

    // SHOW_END closes a camera 3 that never came back.
    CHECK(led.log("CAM_DROPOUT", obj({{"cam", "CAM_3_WIDE"}}), "operator"));
    g_now += 5000;
    CHECK(led.log("SHOW_END", json::Value::object(), "operator"));
    {
        const auto c3 = led.incidents(day, "CAM_3_ABANDONED");
        CHECK_EQ(c3.size(), 2u);
        if (c3.size() == 2)
            CHECK(c3[1].summary.find("never came back") != std::string::npos);
    }

    // A batch caller gives its own frame.
    CHECK(led.log("CAM_CUT", obj({{"cam", "CAM_2_GARY_CU"}}), "batch", 180, &err, &ev));
    CHECK_EQ(ev.frame, 180);

    // Midnight: a new day, a new log, no incidents yet.
    g_now = utc_ms(2026, 12, 17, 0, 0, 1);
    CHECK(led.date() == "2026-12-17");
    CHECK_EQ(led.frame_now(), 60);
    CHECK(led.log("CALLER_HANGUP", obj({{"caller", "Gus"}}), "phone"));
    CHECK(fs::exists(archive + "/2026-12-17/events.jsonl"));
    CHECK_EQ(led.incidents("2026-12-17", "CALLER_HANGUP").size(), 1u);
    CHECK_EQ(led.incidents(day, "CALLER_HANGUP").size(), 3u);
    CHECK_EQ(led.counts().events, 1);

    fs::remove_all(root);
    CHECK_DONE();
}
