// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// playplay-spot: make spots from the command line.
#include "playplay/spot/spot.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace playplay;
using namespace playplay::spot;

namespace {

int usage() {
    std::fputs(
        "usage: playplay-spot new FOLDER [brief options]   start a spot in FOLDER\n"
        "       playplay-spot set FOLDER [brief options]   change the brief\n"
        "       playplay-spot status FOLDER                the stages and where each stands\n"
        "       playplay-spot script FOLDER                print the script\n"
        "       playplay-spot run FOLDER [STAGE|all] [--keys PATH]\n"
        "       playplay-spot approve FOLDER NAME\n"
        "       playplay-spot changes FOLDER NOTE\n"
        "       playplay-spot air FOLDER SCHEDULE_FILE\n"
        "       playplay-spot music MOOD SECONDS OUT.wav [--seed N]\n"
        "       playplay-spot say TEXT...                  print TEXT as the voice will read it\n"
        "brief options: --name --headline --point (again for more) --action --contact\n"
        "  --kind ad|promo|psa|announcement --seconds N --aspect 16:9|9:16|1:1|4:5 --mood MOOD\n"
        "  --writer rules|model --route ROUTE --seed N --voice auto|piper|espeak|none\n"
        "  --voice-name NAME --voice-model PATH --speed X --music none|composed|file --music-file PATH\n"
        "  --level DB --duck off|light|normal|strong --layout standard|center|lower\n"
        "  --colours RRGGBB,RRGGBB,RRGGBB --photo PNG --dip --cut --clear-points\n"
        "stages: material script voice music look finish\n",
        stderr);
    return 2;
}

std::string default_keys() {
    if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x) return std::string(x) + "/playplay/ai-keys";
    if (const char* h = std::getenv("HOME"); h && *h) return std::string(h) + "/.config/playplay/ai-keys";
    return {};
}

std::uint32_t hex(const std::string& s) { return std::uint32_t(std::strtoul(s.c_str(), nullptr, 16) & 0xFFFFFF); }

/// Applies brief options from argv[i...]; returns false on a bad one.
bool apply(Brief& b, int argc, char** argv, int i) {
    for (; i < argc; ++i) {
        std::string a = argv[i];
        auto val = [&]() -> std::string {
            if (i + 1 >= argc) return {};
            return argv[++i];
        };
        if (a == "--name") b.name = val();
        else if (a == "--headline") b.headline = val();
        else if (a == "--point") b.points.push_back(val());
        else if (a == "--clear-points") b.points.clear();
        else if (a == "--action") b.action = val();
        else if (a == "--contact") b.contact = val();
        else if (a == "--kind") b.kind = val();
        else if (a == "--seconds") b.seconds = std::atoi(val().c_str());
        else if (a == "--aspect") b.aspect = val();
        else if (a == "--mood") b.mood = val();
        else if (a == "--writer") b.writer = val();
        else if (a == "--route") b.route = val();
        else if (a == "--seed") b.seed = std::uint32_t(std::strtoul(val().c_str(), nullptr, 10));
        else if (a == "--voice") b.voice.engine = val();
        else if (a == "--voice-name") b.voice.name = val();
        else if (a == "--voice-model") b.voice.model = val();
        else if (a == "--speed") b.voice.speed = std::atof(val().c_str());
        else if (a == "--music") b.music.source = val();
        else if (a == "--music-file") b.music.file = val();
        else if (a == "--level") b.music.level_db = std::atof(val().c_str());
        else if (a == "--duck") b.music.duck = val();
        else if (a == "--layout") b.look.layout = val();
        else if (a == "--photo") b.look.photo = val();
        else if (a == "--dip") b.look.dip = true;
        else if (a == "--cut") b.look.dip = false;
        else if (a == "--colours") {
            std::string v = val();
            std::vector<std::string> parts;
            std::size_t s = 0;
            while (s <= v.size()) {
                auto e = v.find(',', s);
                if (e == std::string::npos) e = v.size();
                parts.push_back(v.substr(s, e - s));
                s = e + 1;
            }
            if (parts.size() > 0 && !parts[0].empty()) b.look.colour_a = hex(parts[0]);
            if (parts.size() > 1 && !parts[1].empty()) b.look.colour_b = hex(parts[1]);
            if (parts.size() > 2 && !parts[2].empty()) b.look.accent = hex(parts[2]);
        } else {
            std::fprintf(stderr, "unknown option: %s\n", a.c_str());
            return false;
        }
    }
    return true;
}

void print_status(const Job& j) {
    for (int i = 0; i < kStageCount; ++i) {
        auto in = j.info(Stage(i));
        std::printf("%-18s %-8s %s\n", stage_label(Stage(i)), to_string(in.state), in.note.c_str());
    }
}

std::optional<Stage> stage_named(const std::string& s) {
    for (int i = 0; i < kStageCount; ++i)
        if (s == to_string(Stage(i))) return Stage(i);
    return std::nullopt;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) return usage();
    std::string cmd = argv[1];

    if (cmd == "say") {
        std::string text;
        for (int i = 2; i < argc; ++i) text += (i > 2 ? " " : "") + std::string(argv[i]);
        std::printf("%s\n", speakable(text).c_str());
        return 0;
    }
    if (cmd == "music") {
        if (argc < 5) return usage();
        std::uint32_t seed = 1;
        if (argc >= 7 && std::string(argv[5]) == "--seed") seed = std::uint32_t(std::strtoul(argv[6], nullptr, 10));
        Audio a = compose(argv[2], std::atof(argv[3]), seed);
        std::string err;
        if (!save_wav(argv[4], a, &err)) {
            std::fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
        std::printf("%s: %.1f s, %d bpm\n", argv[4], a.seconds(), mood_tempo(argv[2], seed));
        return 0;
    }
    if (argc < 3) return usage();
    std::string folder = argv[2];

    if (cmd == "new") {
        Brief b;
        if (!apply(b, argc, argv, 3)) return 2;
        Job j(folder, b);
        std::string err;
        if (!j.save(&err)) {
            std::fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
        print_status(j);
        return 0;
    }
    std::string err;
    auto job = Job::open(folder, &err);
    if (!job) {
        std::fprintf(stderr, "%s\n", err.c_str());
        return 1;
    }
    Job& j = *job;
    if (cmd == "set") {
        Brief b = j.brief();
        if (!apply(b, argc, argv, 3)) return 2;
        j.set_brief(b);
        j.save();
        print_status(j);
        return 0;
    }
    if (cmd == "status") {
        print_status(j);
        return 0;
    }
    if (cmd == "script") {
        int n = 0;
        for (const auto& s : j.script().scenes) {
            std::printf("%d. %s\n", ++n, s.headline.c_str());
            if (!s.sub.empty()) std::printf("   %s\n", s.sub.c_str());
            std::printf("   voice: %s\n", s.narration.c_str());
        }
        for (const auto& note : j.script().notes) std::printf("note: %s\n", note.c_str());
        return 0;
    }
    if (cmd == "run") {
        std::string which = "all", keys = default_keys();
        for (int i = 3; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "--keys" && i + 1 < argc) keys = argv[++i];
            else which = a;
        }
        std::unique_ptr<edit::ai::Harness> h;
        if (j.brief().writer == "model") h = std::make_unique<edit::ai::Harness>(edit::ai::Settings::from_env(keys));
        bool ok;
        if (which == "all") {
            ok = j.run_all(h.get());
        } else {
            auto st = stage_named(which);
            if (!st) return usage();
            ok = j.run(*st, h.get());
        }
        j.save();
        print_status(j);
        return ok ? 0 : 1;
    }
    if (cmd == "approve" && argc >= 4) {
        if (!j.approve(argv[3])) {
            std::fprintf(stderr, "nothing to approve yet: %s\n", j.info(Stage::Review).note.c_str());
            return 1;
        }
        print_status(j);
        return 0;
    }
    if (cmd == "changes" && argc >= 4) {
        j.ask_changes(argv[3]);
        print_status(j);
        return 0;
    }
    if (cmd == "air" && argc >= 4) {
        if (!j.air(argv[3], &err)) {
            std::fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
        print_status(j);
        return 0;
    }
    return usage();
}
