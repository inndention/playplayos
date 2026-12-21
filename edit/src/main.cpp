// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// playplay-staredit: Star Edit without a screen. Makes and changes .starproj
// projects from the shell or a script, and talks to the model harness.
#include "playplay/edit/ai.hpp"
#include "playplay/edit/project.hpp"

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <string>
#include <cerrno>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <vector>

using namespace playplay::edit;

extern char** environ;

namespace {

int usage() {
    std::fputs(
        "usage: playplay-staredit new PROJECT [--format NAME] [--title TEXT]\n"
        "       playplay-staredit info PROJECT\n"
        "       playplay-staredit add-media PROJECT FILE [--seconds N]\n"
        "       playplay-staredit place PROJECT MEDIA_ID TRACK AT_SECONDS [LENGTH_SECONDS]\n"
        "       playplay-staredit card PROJECT title|lower-third|colour|caption AT_SECONDS LENGTH_SECONDS TEXT [SUB]\n"
        "       playplay-staredit split PROJECT CLIP_ID AT_SECONDS\n"
        "       playplay-staredit razor PROJECT AT_SECONDS\n"
        "       playplay-staredit delete PROJECT CLIP_ID [--ripple]\n"
        "       playplay-staredit move PROJECT CLIP_ID TRACK AT_SECONDS\n"
        "       playplay-staredit marker PROJECT AT_SECONDS [LABEL]\n"
        "       playplay-staredit scene PROJECT CLIP_ID [CHANGE...] [--anim DIR]   (a PlayPlay Studio clip: change it, re-render)\n"
        "       playplay-staredit ask PROJECT QUESTION [--route haiku|sonnet|plan]\n"
        "       playplay-staredit models [--keys PATH]\n"
        "       playplay-staredit set-key openrouter|anthropic|gemini [--keys PATH]   (reads the key from stdin)\n"
        "  TRACK is a number from 0 (V1) or a name: V1 V2 CG Voice Music FX\n"
        "  formats: 1080p29.97 1080p30 720p29.97 vertical square 4:3\n",
        stderr);
    return 2;
}

std::string default_keys() {
    if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x)
        return std::string(x) + "/playplay/ai-keys";
    if (const char* h = std::getenv("HOME"); h && *h)
        return std::string(h) + "/.config/playplay/ai-keys";
    return {};
}

std::optional<double> number(const std::string& s) {
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (s.empty() || *end)
        return std::nullopt;
    return v;
}

Us seconds(const std::string& s) {
    const auto v = number(s);
    if (!v || *v < 0) {
        std::fprintf(stderr, "not a time in seconds: %s\n", s.c_str());
        std::exit(2);
    }
    return Us(*v * double(kSecond) + 0.5);
}

int track_of(const Project& p, const std::string& s) {
    for (std::size_t i = 0; i < p.tracks.size(); ++i)
        if (p.tracks[i].name == s)
            return int(i);
    const auto v = number(s);
    if (v && *v >= 0 && *v < double(p.tracks.size()))
        return int(*v);
    std::fprintf(stderr, "no track %s\n", s.c_str());
    std::exit(2);
}

Editor open(const std::string& path) {
    std::string why;
    auto p = load_project(path, &why);
    if (!p) {
        std::fprintf(stderr, "can't open %s: %s\n", path.c_str(), why.c_str());
        std::exit(1);
    }
    return Editor(std::move(*p));
}

int save(const Editor& e, const std::string& path) {
    std::string why;
    if (!save_project(e.project(), path, &why)) {
        std::fprintf(stderr, "can't save %s: %s\n", path.c_str(), why.c_str());
        return 1;
    }
    return 0;
}

int done(bool ok, const Editor& e, const std::string& path, const std::string& what) {
    if (!ok) {
        std::fprintf(stderr, "%s: refused (a locked track, something in the way, or no such clip)\n", what.c_str());
        return 1;
    }
    return save(e, path);
}

void info(const Project& p) {
    std::printf("%s  %dx%d  %d/%d fps  length %s\n", p.title.c_str(), p.format.width, p.format.height, p.format.fps_num,
                p.format.fps_den, timecode(p.duration(), p.format).c_str());
    for (const Media& m : p.media)
        std::printf("  media %-6s %-8s %s\n", m.id.c_str(), to_string(m.kind), m.path.c_str());
    for (std::size_t t = 0; t < p.tracks.size(); ++t) {
        const Track& tr = p.tracks[t];
        std::printf("  %zu %-6s%s%s\n", t, tr.name.c_str(), tr.mute ? " muted" : "", tr.locked ? " locked" : "");
        for (const Clip& c : tr.clips) {
            std::printf("      clip %-4llu %s - %s  %s%s\n", (unsigned long long)c.id, timecode(c.start, p.format).c_str(),
                        timecode(c.end(), p.format).c_str(), c.card ? ("[" + c.card->style + "] " + c.card->text).c_str() : c.media.c_str(),
                        c.transition.kind != TransitionKind::Cut ? (std::string(" in by ") + to_string(c.transition.kind)).c_str() : "");
            if (auto l = scene_link(c))
                std::printf("           scene %s \"%s\" from %s, version %s\n", l->shot.c_str(), l->name.c_str(),
                            l->studio.c_str(), l->state.c_str());
        }
    }
    for (const Marker& m : p.markers)
        std::printf("  marker %s %s\n", timecode(m.at, p.format).c_str(), m.label.c_str());
}

/// Runs argv (no shell), output to ours; true when it exits 0.
bool run(const std::vector<std::string>& argv) {
    std::vector<char*> a;
    for (const std::string& s : argv)
        a.push_back(const_cast<char*>(s.c_str()));
    a.push_back(nullptr);
    pid_t pid = 0;
    if (posix_spawnp(&pid, a[0], nullptr, nullptr, a.data(), environ) != 0)
        return false;
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> a(argv + 1, argv + argc);
    if (a.empty())
        return usage();
    auto flag = [&](const std::string& name, std::string def) {
        for (std::size_t i = 0; i + 1 < a.size(); ++i)
            if (a[i] == name) {
                std::string v = a[i + 1];
                a.erase(a.begin() + std::ptrdiff_t(i), a.begin() + std::ptrdiff_t(i) + 2);
                return v;
            }
        return def;
    };
    auto has = [&](const std::string& name) {
        for (std::size_t i = 0; i < a.size(); ++i)
            if (a[i] == name) {
                a.erase(a.begin() + std::ptrdiff_t(i));
                return true;
            }
        return false;
    };
    const std::string cmd = a[0];

    if (cmd == "models" || cmd == "set-key") {
        const std::string keys = flag("--keys", default_keys());
        if (cmd == "models") {
            const ai::Harness h(ai::Settings::from_env(keys));
            for (const ai::Route& r : h.settings().routes) {
                std::printf("%s:\n", r.name.c_str());
                for (const auto& [step, ready] : h.readiness(r.name))
                    std::printf("  %-50s %s\n", ai::to_string(step).c_str(),
                                ready ? (step.provider == ai::Provider::Local ? "tried if running" : "ready") : "no key");
            }
            return 0;
        }
        if (a.size() != 2 || keys.empty())
            return usage();
        std::string key;
        std::getline(std::cin, key);
        while (!key.empty() && (key.back() == '\r' || key.back() == ' '))
            key.pop_back();
        if (key.empty()) {
            std::fputs("no key on stdin\n", stderr);
            return 2;
        }
        ai::Settings s = ai::Settings::from_env(keys);
        if (a[1] == "openrouter")
            s.openrouter_key = key;
        else if (a[1] == "anthropic")
            s.anthropic_key = key;
        else if (a[1] == "gemini")
            s.gemini_key = key;
        else
            return usage();
        const auto slash = keys.find_last_of('/');
        if (slash != std::string::npos)
            mkdir(keys.substr(0, slash).c_str(), 0700);
        std::string why;
        if (!ai::save_keys(keys, s, &why)) {
            std::fprintf(stderr, "can't write %s: %s\n", keys.c_str(), why.c_str());
            return 1;
        }
        std::printf("saved the %s key to %s (only you can read it)\n", a[1].c_str(), keys.c_str());
        return 0;
    }

    if (a.size() < 2)
        return usage();
    const std::string path = a[1];

    if (cmd == "new") {
        Format f;
        const std::string fmt = flag("--format", "");
        if (!fmt.empty()) {
            auto got = format_preset(fmt);
            if (!got) {
                std::fprintf(stderr, "no format called %s\n", fmt.c_str());
                return 2;
            }
            f = *got;
        }
        Project p = Project::blank(f);
        p.title = flag("--title", "Untitled");
        return save(Editor(std::move(p)), path);
    }
    if (cmd == "info") {
        info(open(path).project());
        return 0;
    }
    Editor e = open(path);
    const Project& P = e.project();
    if (cmd == "add-media" && a.size() >= 3) {
        const std::string secs = flag("--seconds", "");
        Media m;
        m.path = a[2];
        const std::string ext = m.path.substr(m.path.find_last_of('.') + 1);
        for (const char* x : {"wav", "mp3", "aac", "m4a", "flac", "ogg", "opus"})
            if (ext == x)
                m.kind = MediaKind::Audio;
        for (const char* x : {"png", "jpg", "jpeg", "bmp", "gif", "webp", "tga"})
            if (ext == x)
                m.kind = MediaKind::Image;
        m.length = m.kind == MediaKind::Image ? 0 : secs.empty() ? 10 * kSecond : seconds(secs);
        const std::string id = e.import(std::move(m));
        std::printf("%s\n", id.c_str());
        return save(e, path);
    }
    if (cmd == "place" && a.size() >= 5) {
        const std::uint64_t id = e.add_media(track_of(P, a[3]), a[2], seconds(a[4]), a.size() > 5 ? seconds(a[5]) : 0);
        if (id)
            std::printf("%llu\n", (unsigned long long)id);
        return done(id != 0, e, path, "place");
    }
    if (cmd == "card" && a.size() >= 6) {
        Card c;
        c.style = a[2];
        c.text = a[5];
        c.sub = a.size() > 6 ? a[6] : "";
        int cg = 2;
        for (std::size_t i = 0; i < P.tracks.size(); ++i)
            if (P.tracks[i].kind == TrackKind::Overlay) {
                cg = int(i);
                break;
            }
        const std::uint64_t id = e.add_card(cg, c, seconds(a[3]), seconds(a[4]));
        if (id)
            std::printf("%llu\n", (unsigned long long)id);
        return done(id != 0, e, path, "card");
    }
    if (cmd == "split" && a.size() >= 4)
        return done(e.split(std::strtoull(a[2].c_str(), nullptr, 10), seconds(a[3])) != 0, e, path, "split");
    if (cmd == "razor" && a.size() >= 3)
        return done(e.razor(seconds(a[2])) > 0, e, path, "razor");
    if (cmd == "delete" && a.size() >= 3) {
        const bool ripple = has("--ripple");
        return done(e.remove(std::strtoull(a[2].c_str(), nullptr, 10), ripple), e, path, "delete");
    }
    if (cmd == "move" && a.size() >= 5)
        return done(e.move(std::strtoull(a[2].c_str(), nullptr, 10), track_of(P, a[3]), seconds(a[4])), e, path, "move");
    if (cmd == "marker" && a.size() >= 3) {
        e.add_marker(seconds(a[2]), a.size() > 3 ? a[3] : "");
        return save(e, path);
    }
    if (cmd == "scene" && a.size() >= 3) {
        const std::uint64_t id = std::strtoull(a[2].c_str(), nullptr, 10);
        const std::string anim = flag("--anim", "");
        for (const Track& t : P.tracks)
            for (const Clip& c : t.clips) {
                if (c.id != id)
                    continue;
                const auto l = scene_link(c);
                if (!l) {
                    std::fprintf(stderr, "clip %s wasn't rendered by PlayPlay Studio\n", a[2].c_str());
                    return 1;
                }
                if (a.size() == 3) {
                    std::printf("shot %s \"%s\" in %s, version %s\nchanges:", l->shot.c_str(), l->name.c_str(),
                                l->studio.c_str(), l->state.c_str());
                    for (const SceneTool& st : scene_tools()) {
                        std::printf(" |");
                        for (const std::string& w : st.args)
                            std::printf(" %s", w.c_str());
                    }
                    std::printf("\n");
                    return 0;
                }
                const std::vector<std::string> change(a.begin() + 3, a.end());
                for (const auto& cmdline : scene_commands(*l, path, change, anim))
                    if (!run(cmdline)) {
                        std::fprintf(stderr, "%s %s failed\n", cmdline[0].c_str(), cmdline.size() > 2 ? cmdline[2].c_str() : "");
                        return 1;
                    }
                return 0;
            }
        std::fprintf(stderr, "no clip %s\n", a[2].c_str());
        return 1;
    }
    if (cmd == "ask" && a.size() >= 3) {
        const std::string keys = flag("--keys", default_keys());
        ai::Request r;
        r.route = flag("--route", "sonnet");
        r.system = "You help an editor cut news and promo videos in PlayPlay Star Edit. Times are in microseconds. "
                   "Here is the project:\n" +
                   playplay::json::dump(to_json(P), 0);
        r.messages = {{"user", a[2]}};
        const ai::Harness h(ai::Settings::from_env(keys));
        const ai::Result res = h.complete(r);
        for (const ai::Attempt& at : res.attempts)
            if (!at.skipped)
                std::fprintf(stderr, "  %s: %s\n", ai::to_string(at.step).c_str(),
                             at.error.empty() ? "answered" : at.error.c_str());
        if (!res.ok) {
            std::fprintf(stderr, "%s\n", res.error.c_str());
            return 1;
        }
        std::printf("%s\n", res.text.c_str());
        return 0;
    }
    return usage();
}
