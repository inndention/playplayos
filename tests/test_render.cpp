// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Render planning: the presets, the ffmpeg arguments a timeline and a file
// become, the volume curve expression and ffmpeg's progress lines. When
// ffmpeg is on the machine, a small timeline is also rendered for real and
// its length checked.
#include "check.hpp"
#include "playplay/edit/render.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

using namespace playplay::edit;
namespace R = playplay::edit::render;

namespace {

constexpr Us S = kSecond;

bool has(const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); }

std::string after(const std::vector<std::string>& v, const std::string& s) {
    auto it = std::find(v.begin(), v.end(), s);
    return it != v.end() && it + 1 != v.end() ? *(it + 1) : std::string();
}

bool contains(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

R::Tools fake_tools() {
    R::Tools t;
    t.has_audio = [](const std::string& path) { return path.find("silent") == std::string::npos; };
    t.card_picture = [](const Card& c, const Format&) { return "/tmp/card-" + c.style + ".png"; };
    return t;
}

Project sample() {
    Editor e(Project::blank());
    Media a{"", "/media/a.mp4", "a", MediaKind::Video, 20 * S, {}};
    Media b{"", "/media/b-silent.mp4", "b", MediaKind::Video, 20 * S, {}};
    Media m{"", "/media/song.wav", "song", MediaKind::Audio, 60 * S, {}};
    const std::string ia = e.import(a), ib = e.import(b), im = e.import(m);
    const auto c1 = e.add_media(0, ia, 0, 4 * S);
    const auto c2 = e.add_media(0, ib, 4 * S, 4 * S);
    e.set_transition(c2, {TransitionKind::Dissolve, S / 2, {}});
    e.set_speed(c1, 2.0);
    Card card;
    card.style = "lower-third";
    card.text = "Hello";
    e.add_card(2, card, S, 2 * S);
    const auto mu = e.add_media(4, im, 0, 8 * S);
    e.set_key(mu, true, {0, 0.5});
    e.set_key(mu, true, {2 * S, 1.0});
    e.set_fades(mu, 0, S);
    return e.project();
}

void presets_ok() {
    CHECK(R::presets().size() >= 5);
    CHECK(R::find_preset("h264") != nullptr);
    CHECK(R::find_preset("mpeg2-air") && R::find_preset("mpeg2-air")->ext == ".ts");
    CHECK(R::find_preset("wav") && R::find_preset("wav")->video.empty());
    CHECK(R::find_preset("nope") == nullptr);
}

void small_helpers() {
    CHECK(R::seconds(1'500'000) == "1.5");
    CHECK(R::seconds(0) == "0");
    CHECK(R::seconds(2 * S) == "2");
    CHECK(R::curve_expr({}) == "1");
    CHECK(R::curve_expr({{0, 0.25}}) == "0.25");
    const std::string e = R::curve_expr({{0, 0.5}, {2 * S, 1.0}});
    CHECK(e == "if(lt(t,0),0.5,if(lt(t,2),(0.5+(0.5)*(t-0)/2),1))");
    bool ended = false;
    auto t = R::progress_line("out_time_us=2500000", ended);
    CHECK(t && *t == 2'500'000 && !ended);
    t = R::progress_line("out_time_ms=1000", ended);
    CHECK(t && *t == 1000);
    CHECK(!R::progress_line("frame=12", ended));
    CHECK(!R::progress_line("out_time_us=N/A", ended));
    CHECK(!R::progress_line("progress=continue", ended) && !ended);
    CHECK(!R::progress_line("progress=end", ended) && ended);
}

void timeline_plan() {
    const Project p = sample();
    const R::Plan plan = R::plan_timeline(p, *R::find_preset("h264"), "/out/x.mp4", fake_tools());
    CHECK(plan.ok());
    CHECK(plan.feed.empty());
    CHECK_EQ(plan.duration, 8 * S);
    CHECK(plan.argv.front() == "ffmpeg");
    CHECK(plan.argv.back() == "/out/x.mp4");
    CHECK(has(plan.argv, "-n")); // never writes over a file
    CHECK(after(plan.argv, "-progress") == "pipe:1");
    CHECK(*(plan.argv.end() - 7) == "-t" && *(plan.argv.end() - 6) == "8");
    CHECK(has(plan.argv, "/media/a.mp4") && has(plan.argv, "/media/b-silent.mp4"));
    CHECK(has(plan.argv, "/media/song.wav") && has(plan.argv, "/tmp/card-lower-third.png"));
    CHECK(after(plan.argv, "-c:v") == "libx264");
    const std::string fc = after(plan.argv, "-filter_complex");
    CHECK(contains(fc, "color=c=black:s=1920x1080:r=30000/1001"));
    CHECK(contains(fc, "setpts=PTS/2")); // the 2x clip
    CHECK(contains(fc, "atempo=2"));
    CHECK(contains(fc, "fade=t=in:st=0:d=0.5:alpha=1")); // the dissolve
    CHECK(contains(fc, "between(t,4,8)"));
    CHECK(contains(fc, "volume='if(lt(t,0),0.5"));
    CHECK(contains(fc, "afade=t=out:st=7:d=1"));
    CHECK(contains(fc, "amix=inputs=3:normalize=0")); // silence, clip 1's sound and the song (clip 2 is silent)
    CHECK(contains(fc, "[vout]") && contains(fc, "[aout]"));
    CHECK(plan.warnings.empty());

    // The 2x clip shows 4 s of its source in 2 s.
    CHECK_EQ(p.tracks[0].clips[0].length, 2 * S);
    const auto ss = std::find(plan.argv.begin(), plan.argv.end(), "/media/a.mp4");
    CHECK(ss != plan.argv.end() && *(ss - 2) == "4" && *(ss - 3) == "-t");

    // In and out: only that part.
    Project q = p;
    q.in = 2 * S;
    q.out = 5 * S;
    const R::Plan part = R::plan_timeline(q, *R::find_preset("h264-proxy"), "/out/y.mp4", fake_tools());
    CHECK(part.ok());
    CHECK_EQ(part.duration, 3 * S);
    CHECK(contains(after(part.argv, "-filter_complex"), "trim=start=2:end=5"));
    CHECK(contains(after(part.argv, "-filter_complex"), "scale=-2:540"));

    // Sound only.
    const R::Plan wav = R::plan_timeline(p, *R::find_preset("wav"), "/out/z.wav", fake_tools());
    CHECK(wav.ok());
    CHECK(!has(wav.argv, "[vout]") && has(wav.argv, "[aout]"));
    CHECK(!has(wav.argv, "/tmp/card-lower-third.png"));

    // No card pictures: left out, with a warning.
    R::Tools no_cards = fake_tools();
    no_cards.card_picture = nullptr;
    const R::Plan nc = R::plan_timeline(p, *R::find_preset("h264"), "/out/x.mp4", no_cards);
    CHECK(nc.ok() && nc.warnings.size() == 1);

    // Wipes warn.
    Editor e(p);
    e.set_transition(p.tracks[0].clips[1].id, {TransitionKind::Wipe, S / 2, {}});
    const R::Plan wp = R::plan_timeline(e.project(), *R::find_preset("h264"), "/o.mp4", fake_tools());
    CHECK(wp.ok() && !wp.warnings.empty());

    // An empty timeline.
    const R::Plan none = R::plan_timeline(Project::blank(), *R::find_preset("h264"), "/o.mp4", fake_tools());
    CHECK(!none.ok() && !none.error.empty());
}

void file_plan() {
    const R::Plan a = R::plan_file("/m/in.mxf", 10 * S, *R::find_preset("mpeg2-air"), "/o/in.ts", fake_tools());
    CHECK(a.ok() && a.feed.empty());
    CHECK(after(a.argv, "-i") == "/m/in.mxf");
    CHECK(after(a.argv, "-c:v") == "mpeg2video" && after(a.argv, "-c:a") == "ac3");
    // Top field first goes on the frames: FFmpeg 9 refuses -top.
    CHECK(after(a.argv, "-vf") == "setfield=tff" && !has(a.argv, "-top"));
    CHECK_EQ(a.duration, 10 * S);

    const R::Plan b =
        R::plan_file("/m/in.mxf", 10 * S, *R::find_preset("prores"), "/o/in.mov", fake_tools(), "/s/upscale.vpy");
    CHECK(b.ok());
    CHECK(!b.feed.empty() && b.feed[0] == "vspipe");
    CHECK(has(b.feed, "src=/m/in.mxf") && has(b.feed, "/s/upscale.vpy") && b.feed.back() == "-");
    CHECK(after(b.argv, "-f") == "yuv4mpegpipe");
    CHECK(has(b.argv, "1:a?"));

    CHECK(!R::plan_file("/m/in.mxf", 10 * S, *R::find_preset("wav"), "/o.wav", fake_tools(), "/s/x.vpy").ok());
    CHECK(!R::plan_file("", 10 * S, *R::find_preset("h264"), "/o.mp4", fake_tools()).ok());
}

void scaling_and_captions() {
    // the scalers: bicubic is ffmpeg's own default, the rest name themselves
    CHECK(R::scale_filter("-2", "540", "bicubic") == "scale=-2:540");
    CHECK(R::scale_filter("-2", "540", "lanczos") == "scale=-2:540:flags=lanczos");
    CHECK(R::scale_filter("-2", "540", "zscale") == "zscale=w=-2:h=540:f=spline36");
    CHECK(R::scale_filter("1920", "1080", "zscale", "force_original_aspect_ratio=decrease") ==
          "scale=1920:1080:force_original_aspect_ratio=decrease:flags=spline");
    CHECK(R::scale_filter("-2", "540", "nonsense") == "scale=-2:540");
    CHECK(R::known_scaler("spline") && !R::known_scaler("nearest-ish"));
    R::Tools t = fake_tools();
    t.scaler = "lanczos";
    const R::Plan p = R::plan_file("/m/in.mxf", 10 * S, *R::find_preset("h264-proxy"), "/o/p.mp4", t);
    CHECK(after(p.argv, "-vf") == "scale=-2:540:flags=lanczos");

    // frame-rate changes: motion-compensated, blended or repeated
    CHECK(R::known_render_rate("59.94") && R::known_render_rate("120000/1001") && R::known_render_rate("25"));
    CHECK(!R::known_render_rate("") && !R::known_render_rate("59") && !R::known_render_rate("241/1") &&
          !R::known_render_rate("1/2") && !R::known_render_rate("a/b") && !R::known_render_rate("/1"));
    CHECK(R::known_retimer("motion") && R::known_retimer("blend") && R::known_retimer("repeat") &&
          !R::known_retimer("warp"));
    CHECK(R::retime_filter("", "motion").empty() && R::retime_filter("59", "motion").empty());
    CHECK(R::retime_filter("59.94", "motion") ==
          "minterpolate=fps=60000/1001:mi_mode=mci:mc_mode=aobmc:me_mode=bidir:vsbmc=1");
    CHECK(R::retime_filter("50", "blend") == "framerate=fps=50");
    CHECK(R::retime_filter("23.976", "repeat") == "fps=24000/1001");
    t.rate = "59.94";
    t.retime = "motion";
    const R::Plan pr = R::plan_file("/m/in.mxf", 10 * S, *R::find_preset("h264-proxy"), "/o/p.mp4", t);
    CHECK(after(pr.argv, "-vf") ==
          "scale=-2:540:flags=lanczos,minterpolate=fps=60000/1001:mi_mode=mci:mc_mode=aobmc:me_mode=bidir:vsbmc=1");
    t.rate = "30";
    t.retime = "repeat";
    const R::Plan pw = R::plan_file("/m/in.mxf", 10 * S, *R::find_preset("wav"), "/o/p.wav", t);
    CHECK(after(pw.argv, "-vf").empty()); // no picture, nothing to retime

    // both escaping levels: the option's, then the graph's
    CHECK(R::filter_value("/a/b.bin") == "/a/b.bin");
    CHECK(R::filter_value("/x, y's [1];z:w") == "/x\\, y\\\\\\'s \\[1\\]\\;z\\\\:w");

    const R::Plan c = R::plan_captions("/m/talk.mp4", 90 * S, "/models/ggml-base.en.bin", "/o/.t.srt", fake_tools());
    CHECK(c.ok() && c.feed.empty());
    CHECK(after(c.argv, "-i") == "/m/talk.mp4" && after(c.argv, "-map") == "0:a:0");
    const std::string af = after(c.argv, "-af");
    CHECK(af.find("aresample=16000,whisper=model=/models/ggml-base.en.bin:language=en:") == 0);
    CHECK(af.find(":destination=/o/.t.srt:format=srt") != std::string::npos);
    CHECK(after(c.argv, "-f") == "null" && c.argv.back() == "-");
    CHECK_EQ(c.duration, 90 * S);
    const R::Plan m = R::plan_captions("/m/talk.mp4", 90 * S, "/models/ggml-small.bin", "/o/t.srt", fake_tools());
    CHECK(after(m.argv, "-af").find(":language=auto:") != std::string::npos);
    CHECK(!R::plan_captions("/m/talk.mp4", 90 * S, "", "/o/t.srt", fake_tools()).ok());
}

int run(const std::vector<std::string>& argv) {
    const pid_t pid = fork();
    if (pid == 0) {
        std::vector<char*> a;
        for (const auto& s : argv)
            a.push_back(const_cast<char*>(s.c_str()));
        a.push_back(nullptr);
        if (!freopen("/dev/null", "w", stdout)) {
        }
        execvp(a[0], a.data());
        _exit(127);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

double probe_seconds(const std::string& path) {
    const std::string cmd = "ffprobe -v error -show_entries format=duration -of csv=p=0 '" + path + "'";
    FILE* f = popen(cmd.c_str(), "r");
    if (!f)
        return -1;
    char b[64] = {};
    const bool got = std::fgets(b, sizeof b, f) != nullptr;
    pclose(f);
    return got ? std::atof(b) : -1;
}

void live_render() {
    if (run({"ffmpeg", "-version"}) != 0) {
        std::puts("ffmpeg not here: skipping the live render");
        return;
    }
    char dir[] = "/tmp/pp-render-XXXXXX";
    if (!mkdtemp(dir))
        return;
    const std::string d = dir;
    const std::string clip = d + "/a.mp4", song = d + "/song.wav";
    CHECK(run({"ffmpeg", "-nostdin", "-loglevel", "error", "-f", "lavfi", "-i", "testsrc=s=320x240:r=25:d=6", "-f",
               "lavfi", "-i", "sine=f=440:d=6", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac", "-shortest",
               clip}) == 0);
    CHECK(run({"ffmpeg", "-nostdin", "-loglevel", "error", "-f", "lavfi", "-i", "sine=f=220:d=10", song}) == 0);

    Format f;
    f.width = 640;
    f.height = 360;
    f.fps_num = 25;
    f.fps_den = 1;
    Editor e(Project::blank(f));
    const std::string ia = e.import({"", clip, "a", MediaKind::Video, 6 * S, {}});
    const std::string im = e.import({"", song, "song", MediaKind::Audio, 10 * S, {}});
    const auto c1 = e.add_media(0, ia, 0, 2 * S);
    e.set_speed(c1, 2.0);
    const auto c2 = e.add_media(1, ia, S, 2 * S);
    e.set_fades(c2, S / 2, S / 2);
    const auto mu = e.add_media(4, im, 0, 3 * S);
    e.set_key(mu, true, {0, 0.2});
    e.set_key(mu, true, {S, 0.8});

    R::Tools tools;
    tools.has_audio = [](const std::string&) { return true; };
    const std::string out = d + "/out.mp4";
    R::Plan plan = R::plan_timeline(e.project(), *R::find_preset("h264-proxy"), out, tools);
    CHECK(plan.ok());
    CHECK_EQ(plan.duration, 3 * S);
    const int rc = run(plan.argv);
    CHECK_EQ(rc, 0);
    const double got = probe_seconds(out);
    CHECK(got > 2.8 && got < 3.3);
    // -n: a second render to the same name leaves the first alone (ffmpeg
    // still exits 0 then, so the queue picks free names itself).
    run(plan.argv);
    CHECK(probe_seconds(out) > 2.8);

    const std::string ts = d + "/a.ts";
    plan = R::plan_file(clip, 6 * S, *R::find_preset("mpeg2-air"), ts, tools);
    CHECK_EQ(run(plan.argv), 0);
    const double got2 = probe_seconds(ts);
    CHECK(got2 > 5.5 && got2 < 6.5);

    for (const char* name : {"/a.mp4", "/song.wav", "/out.mp4", "/a.ts"})
        std::remove((d + name).c_str());
    rmdir(dir);
}

} // namespace

int main() {
    presets_ok();
    small_helpers();
    timeline_plan();
    file_plan();
    scaling_and_captions();
    live_render();
    CHECK_DONE();
}
