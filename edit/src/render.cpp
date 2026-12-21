// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Planning renders: a timeline becomes one ffmpeg filter graph. The tracks
// are laid over a black frame from the bottom (V1) up, each clip trimmed,
// timed, scaled to the frame and faded; the sound of every clip is timed,
// set to its volume curve and mixed. The marked part (in to out) is cut
// from the result at the end.
#include "playplay/edit/render.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace playplay::edit::render {

namespace {

std::vector<std::string> v(std::initializer_list<const char*> l) { return {l.begin(), l.end()}; }

std::string num(double d) {
    char b[48];
    std::snprintf(b, sizeof b, "%.6f", d);
    std::string s = b;
    while (!s.empty() && s.back() == '0')
        s.pop_back();
    if (!s.empty() && s.back() == '.')
        s.pop_back();
    return s.empty() || s == "-0" ? "0" : s;
}

/// Speed changes for sound: atempo takes 0.5 to 2 at a time.
std::string tempo_chain(double speed) {
    std::string out;
    while (speed > 2.0 + 1e-9) {
        out += ",atempo=2";
        speed /= 2;
    }
    while (speed < 0.5 - 1e-9) {
        out += ",atempo=0.5";
        speed /= 0.5;
    }
    if (std::abs(speed - 1) > 1e-9)
        out += ",atempo=" + num(speed);
    return out;
}

} // namespace

const std::vector<Preset>& presets() {
    static const std::vector<Preset> p = {
        {"h264", "H.264 MP4, for the web and phones", ".mp4",
         v({"-c:v", "libx264", "-preset", "medium", "-crf", "20", "-pix_fmt", "yuv420p"}),
         v({"-c:a", "aac", "-b:a", "192k"}), v({"-movflags", "+faststart"}), 0, {}},
        {"h264-proxy", "H.264 540p proxy, small and quick", ".mp4",
         v({"-c:v", "libx264", "-preset", "veryfast", "-crf", "26", "-pix_fmt", "yuv420p"}),
         v({"-c:a", "aac", "-b:a", "128k"}), v({"-movflags", "+faststart"}), 540, {}},
        {"mpeg2-air", "MPEG-2 transport stream for air (interlaced, AC-3)", ".ts",
         v({"-c:v", "mpeg2video", "-b:v", "15M", "-maxrate", "18M", "-bufsize", "7340032", "-g", "15", "-bf", "2",
            "-flags", "+ilme+ildct", "-pix_fmt", "yuv420p"}),
         v({"-c:a", "ac3", "-b:a", "384k"}), v({"-f", "mpegts"}), 0, "setfield=tff"}, // top field first, on the frames: FFmpeg 9 has no -top
        {"prores", "ProRes 422 HQ, for finishing elsewhere", ".mov",
         v({"-c:v", "prores_ks", "-profile:v", "3", "-pix_fmt", "yuv422p10le"}), v({"-c:a", "pcm_s24le"}), {}, 0, {}},
        {"wav", "WAV, the sound only", ".wav", {}, v({"-c:a", "pcm_s24le"}), {}, 0, {}},
    };
    return p;
}

const std::vector<std::string>& scalers() {
    static const std::vector<std::string> s = {"bicubic", "bilinear", "lanczos", "spline", "zscale"};
    return s;
}

bool known_scaler(const std::string& name) {
    const auto& s = scalers();
    return std::find(s.begin(), s.end(), name) != s.end();
}

std::string scale_filter(const std::string& w, const std::string& h, const std::string& scaler,
                         const std::string& extra) {
    const std::string sc = known_scaler(scaler) ? scaler : "bicubic";
    if (sc == "zscale" && extra.empty())
        return "zscale=w=" + w + ":h=" + h + ":f=spline36";
    std::string f = "scale=" + w + ":" + h;
    if (!extra.empty())
        f += ":" + extra;
    if (sc != "bicubic")
        f += ":flags=" + (sc == "zscale" ? std::string("spline") : sc);
    return f;
}

const std::vector<std::string>& render_rates() {
    static const std::vector<std::string> r = {"23.976", "24", "25", "29.97", "30", "50", "59.94", "60", "120"};
    return r;
}

namespace {
/// A rate as FFmpeg takes it ("60000/1001"), or empty when it isn't one.
std::string rate_expr(const std::string& rate) {
    if (rate == "23.976")
        return "24000/1001";
    if (rate == "29.97")
        return "30000/1001";
    if (rate == "59.94")
        return "60000/1001";
    const auto& r = render_rates();
    if (std::find(r.begin(), r.end(), rate) != r.end())
        return rate;
    const auto slash = rate.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 == rate.size() || rate.size() > 16)
        return {};
    for (std::size_t k = 0; k < rate.size(); ++k)
        if (k != slash && (rate[k] < '0' || rate[k] > '9'))
            return {};
    const long n = std::atol(rate.substr(0, slash).c_str()), d = std::atol(rate.substr(slash + 1).c_str());
    if (n <= 0 || d <= 0 || n < d || n > 240L * d)
        return {};
    return rate;
}
} // namespace

bool known_render_rate(const std::string& rate) { return !rate_expr(rate).empty(); }

const std::vector<std::string>& retimers() {
    static const std::vector<std::string> r = {"motion", "blend", "repeat"};
    return r;
}

bool known_retimer(const std::string& name) {
    const auto& r = retimers();
    return std::find(r.begin(), r.end(), name) != r.end();
}

std::string retime_filter(const std::string& rate, const std::string& retime) {
    const std::string e = rate_expr(rate);
    if (e.empty())
        return {};
    if (retime == "repeat")
        return "fps=" + e;
    if (retime == "blend")
        return "framerate=fps=" + e;
    // Motion-compensated: bidirectional motion estimation with overlapped
    // blocks, and variable-size blocks for cleaner edges.
    return "minterpolate=fps=" + e + ":mi_mode=mci:mc_mode=aobmc:me_mode=bidir:vsbmc=1";
}

std::string filter_value(std::string_view v) {
    std::string one, two;
    for (char c : v) {
        if (c == '\\' || c == '\'' || c == ':')
            one += '\\';
        one += c;
    }
    for (char c : one) {
        if (c == '\\' || c == '\'' || c == '[' || c == ']' || c == ',' || c == ';')
            two += '\\';
        two += c;
    }
    return two;
}

const Preset* find_preset(const std::string& name) {
    for (const Preset& p : presets())
        if (p.name == name)
            return &p;
    return nullptr;
}

std::string seconds(Us t) { return num(double(t) / double(kSecond)); }

std::string curve_expr(const std::vector<Key>& keys, double scale) {
    if (keys.empty())
        return num(scale);
    if (keys.size() == 1)
        return num(keys[0].value * scale);
    auto val = [&](std::size_t i) { return num(keys[i].value * scale); };
    auto at = [&](std::size_t i) { return seconds(keys[i].at); };
    std::string e = val(keys.size() - 1);
    for (std::size_t i = keys.size() - 1; i >= 1; --i) {
        std::string lerp;
        if (keys[i].at <= keys[i - 1].at)
            lerp = val(i);
        else
            lerp = "(" + val(i - 1) + "+(" + num((keys[i].value - keys[i - 1].value) * scale) + ")*(t-" + at(i - 1) +
                   ")/" + seconds(keys[i].at - keys[i - 1].at) + ")";
        e = "if(lt(t," + at(i) + ")," + lerp + "," + e + ")";
    }
    return "if(lt(t," + at(0) + ")," + val(0) + "," + e + ")";
}

Plan plan_captions(const std::string& in, Us length, const std::string& model, const std::string& out,
                   const Tools& tools) {
    Plan plan;
    plan.duration = length;
    if (in.empty() || out.empty()) {
        plan.error = "no file to transcribe";
        return plan;
    }
    if (model.empty()) {
        plan.error = "no Whisper model is installed (Settings, Speech models)";
        return plan;
    }
    const std::string name = model.substr(model.find_last_of('/') + 1);
    const bool english = name.size() > 7 && name.compare(name.size() - 7, 7, ".en.bin") == 0;
    const std::string af = "aresample=16000,whisper=model=" + filter_value(model) +
                           ":language=" + (english ? "en" : "auto") + ":destination=" + filter_value(out) +
                           ":format=srt";
    plan.argv = {tools.ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error", "-i", in, "-map", "0:a:0",
                 "-vn", "-af", af, "-progress", "pipe:1", "-nostats", "-f", "null", "-"};
    return plan;
}

std::optional<Us> progress_line(const std::string& line, bool& ended) {
    if (line.rfind("progress=end", 0) == 0) {
        ended = true;
        return std::nullopt;
    }
    for (const char* key : {"out_time_us=", "out_time_ms="}) { // both are microseconds
        const std::string k = key;
        if (line.rfind(k, 0) == 0) {
            const std::string rest = line.substr(k.size());
            char* end = nullptr;
            const long long n = std::strtoll(rest.c_str(), &end, 10);
            if (end == rest.c_str() || n < 0)
                return std::nullopt;
            return Us(n);
        }
    }
    return std::nullopt;
}

Plan plan_timeline(const Project& p, const Preset& preset, const std::string& out, const Tools& tools) {
    Plan plan;
    const Us total = p.duration();
    const Us from = p.in >= 0 ? std::min(p.in, total) : 0;
    const Us to = p.out > 0 ? std::min(p.out, total) : total;
    if (total <= 0 || to <= from) {
        plan.error = "there is nothing on the timeline to render";
        return plan;
    }
    plan.duration = to - from;
    const bool want_v = !preset.video.empty(), want_a = !preset.audio.empty();
    const Format& f = p.format;
    const std::string size = std::to_string(f.width) + "x" + std::to_string(f.height);
    const std::string W = std::to_string(f.width), H = std::to_string(f.height);
    const std::string fps = std::to_string(f.fps_num) + "/" + std::to_string(f.fps_den);

    std::vector<std::string> inputs;
    std::vector<std::string> graph;
    std::string cur = "base";
    std::vector<std::string> sounds = {"silence"};
    if (want_v)
        graph.push_back("color=c=black:s=" + size + ":r=" + fps + ":d=" + seconds(to) + ",format=yuva420p[base]");
    if (want_a)
        graph.push_back("anullsrc=r=" + std::to_string(f.sample_rate) + ":cl=stereo,atrim=0:" + seconds(to) +
                        "[silence]");
    int n_in = 0, n_layer = 0;
    std::vector<std::string> warned;
    auto warn_once = [&](const std::string& w) {
        if (std::find(warned.begin(), warned.end(), w) == warned.end()) {
            warned.push_back(w);
            plan.warnings.push_back(w);
        }
    };

    for (const Track& t : p.tracks) {
        const bool audio_track = is_audio(t.kind);
        for (const Clip& c : t.clips) {
            if (c.length <= 0 || c.start >= to || c.end() <= from)
                continue;
            const double speed = c.speed > 0 ? c.speed : 1;
            const Us src_len = Us(std::llround(double(c.length) * speed));
            bool picture = false, still = false, sound = false;
            std::vector<std::string> in_args;
            if (c.card) {
                if (audio_track || !want_v)
                    continue;
                const std::string png = tools.card_picture ? tools.card_picture(*c.card, f) : std::string();
                if (png.empty()) {
                    warn_once("title cards couldn't be drawn, so they are left out");
                    continue;
                }
                in_args = {"-loop", "1", "-framerate", fps, "-t", seconds(c.length), "-i", png};
                picture = still = true;
            } else {
                const Media* m = p.find_media(c.media);
                if (!m) {
                    warn_once("a clip's media is missing from the project, so it is left out");
                    continue;
                }
                if (m->kind == MediaKind::Image) {
                    if (audio_track || !want_v)
                        continue;
                    in_args = {"-loop", "1", "-framerate", fps, "-t", seconds(c.length), "-i", m->path};
                    picture = still = true;
                } else {
                    picture = want_v && !audio_track && m->kind == MediaKind::Video;
                    sound = want_a && !t.mute &&
                            (m->kind == MediaKind::Audio ||
                             (m->kind == MediaKind::Video && tools.has_audio && tools.has_audio(m->path)));
                    if (!picture && !sound)
                        continue;
                    in_args = {"-ss", seconds(c.in), "-t", seconds(src_len), "-i", m->path};
                }
            }
            const std::string k = std::to_string(n_in++);
            inputs.insert(inputs.end(), in_args.begin(), in_args.end());
            const std::string S = seconds(c.start), E = seconds(c.end());

            Us fade_in = c.fade_in;
            if (c.transition.kind == TransitionKind::Dissolve || c.transition.kind == TransitionKind::Dip)
                fade_in = std::max(fade_in, c.transition.length);
            else if (c.transition.kind == TransitionKind::Wipe || c.transition.kind == TransitionKind::Stinger)
                warn_once("wipes and stingers render as cuts for now");
            fade_in = std::min(fade_in, c.length);
            const Us fade_out = std::min(c.fade_out, c.length);

            if (picture) {
                std::string ch = "[" + k + ":v]setpts=PTS-STARTPTS";
                if (!still && std::abs(speed - 1) > 1e-9)
                    ch += ",setpts=PTS/" + num(speed);
                ch += "," + scale_filter(W, H, tools.scaler, "force_original_aspect_ratio=decrease") + ",pad=" + W + ":" + H +
                      ":(ow-iw)/2:(oh-ih)/2:color=black@0,fps=" + fps + ",format=yuva420p";
                if (!c.opacity.empty()) {
                    double lo = 1, hi = 0;
                    for (const Key& key : c.opacity) {
                        lo = std::min(lo, key.value);
                        hi = std::max(hi, key.value);
                    }
                    if (hi - lo > 1e-6)
                        warn_once("opacity that changes during a clip renders at its middle value");
                    const double a = std::clamp(value_at(c.opacity, c.length / 2), 0.0, 1.0);
                    if (a < 1)
                        ch += ",colorchannelmixer=aa=" + num(a);
                }
                if (fade_in > 0)
                    ch += ",fade=t=in:st=0:d=" + seconds(fade_in) + ":alpha=1";
                if (fade_out > 0)
                    ch += ",fade=t=out:st=" + seconds(c.length - fade_out) + ":d=" + seconds(fade_out) + ":alpha=1";
                ch += ",setpts=PTS+" + S + "/TB[p" + k + "]";
                graph.push_back(ch);
                const std::string next = "l" + std::to_string(++n_layer);
                graph.push_back("[" + cur + "][p" + k + "]overlay=eof_action=pass:enable='between(t," + S + "," + E +
                                ")'[" + next + "]");
                cur = next;
            }
            if (sound) {
                std::string ch = "[" + k + ":a]asetpts=PTS-STARTPTS" + tempo_chain(speed) +
                                 ",aresample=" + std::to_string(f.sample_rate) + ",aformat=channel_layouts=stereo";
                if (!c.volume.empty())
                    ch += ",volume='" + curve_expr(c.volume) + "':eval=frame";
                if (fade_in > 0)
                    ch += ",afade=t=in:st=0:d=" + seconds(fade_in);
                if (fade_out > 0)
                    ch += ",afade=t=out:st=" + seconds(c.length - fade_out) + ":d=" + seconds(fade_out);
                ch += ",atrim=0:" + seconds(c.length) + ",adelay=" + std::to_string(c.start / 1000) + ":all=1[s" + k +
                      "]";
                graph.push_back(ch);
                sounds.push_back("s" + k);
            }
        }
    }

    const std::string cut = "=start=" + seconds(from) + ":end=" + seconds(to);
    if (want_v) {
        std::string ch = "[" + cur + "]trim" + cut + ",setpts=PTS-STARTPTS";
        if (preset.height > 0)
            ch += "," + scale_filter("-2", std::to_string(preset.height), tools.scaler);
        if (const std::string rt = retime_filter(tools.rate, tools.retime); !rt.empty())
            ch += "," + rt;
        if (!preset.vfilter.empty())
            ch += "," + preset.vfilter;
        ch += "[vout]";
        graph.push_back(ch);
    }
    if (want_a) {
        std::string ch;
        for (const auto& s : sounds)
            ch += "[" + s + "]";
        if (sounds.size() > 1)
            ch += "amix=inputs=" + std::to_string(sounds.size()) + ":normalize=0:duration=first,";
        ch += "atrim" + cut + ",asetpts=PTS-STARTPTS[aout]";
        graph.push_back(ch);
    }
    std::string fc;
    for (const auto& g : graph)
        fc += (fc.empty() ? "" : ";") + g;

    plan.argv = {tools.ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error"};
    plan.argv.insert(plan.argv.end(), inputs.begin(), inputs.end());
    plan.argv.insert(plan.argv.end(), {"-filter_complex", fc});
    if (want_v)
        plan.argv.insert(plan.argv.end(), {"-map", "[vout]"});
    if (want_a)
        plan.argv.insert(plan.argv.end(), {"-map", "[aout]"});
    plan.argv.insert(plan.argv.end(), preset.video.begin(), preset.video.end());
    plan.argv.insert(plan.argv.end(), preset.audio.begin(), preset.audio.end());
    plan.argv.insert(plan.argv.end(), preset.mux.begin(), preset.mux.end());
    plan.argv.insert(plan.argv.end(), {"-t", seconds(plan.duration), "-progress", "pipe:1", "-nostats", "-n", out});
    return plan;
}

Plan plan_file(const std::string& in, Us length, const Preset& preset, const std::string& out, const Tools& tools,
               const std::string& vpy) {
    Plan plan;
    plan.duration = length;
    const bool want_v = !preset.video.empty(), want_a = !preset.audio.empty();
    if (in.empty()) {
        plan.error = "no file to render";
        return plan;
    }
    if (!vpy.empty() && !want_v) {
        plan.error = "a VapourSynth script works on the picture, and this preset has none";
        return plan;
    }
    plan.argv = {tools.ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error"};
    if (!vpy.empty()) {
        plan.feed = {tools.vspipe, "-c", "y4m", "-a", "src=" + in, vpy, "-"};
        plan.argv.insert(plan.argv.end(), {"-f", "yuv4mpegpipe", "-i", "-", "-i", in, "-map", "0:v"});
        if (want_a)
            plan.argv.insert(plan.argv.end(), {"-map", "1:a?"});
    } else {
        plan.argv.insert(plan.argv.end(), {"-i", in});
        if (want_v)
            plan.argv.insert(plan.argv.end(), {"-map", "0:v:0?"});
        if (want_a)
            plan.argv.insert(plan.argv.end(), {"-map", "0:a:0?"});
    }
    if (want_v) {
        std::string vf = preset.height > 0 ? scale_filter("-2", std::to_string(preset.height), tools.scaler) : "";
        if (const std::string rt = retime_filter(tools.rate, tools.retime); !rt.empty())
            vf += (vf.empty() ? "" : ",") + rt;
        if (!preset.vfilter.empty())
            vf += (vf.empty() ? "" : ",") + preset.vfilter;
        if (!vf.empty())
            plan.argv.insert(plan.argv.end(), {"-vf", vf});
    }
    plan.argv.insert(plan.argv.end(), preset.video.begin(), preset.video.end());
    plan.argv.insert(plan.argv.end(), preset.audio.begin(), preset.audio.end());
    plan.argv.insert(plan.argv.end(), preset.mux.begin(), preset.mux.end());
    plan.argv.insert(plan.argv.end(), {"-progress", "pipe:1", "-nostats", "-n", out});
    return plan;
}

} // namespace playplay::edit::render
