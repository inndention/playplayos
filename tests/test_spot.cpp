// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The spot generator: spoken-form text, both script writers, WAV files, the
// composer, the voice engines (with a stand-in runner), the mix, and a whole
// job from brief to schedule, with stale stages and a voided approval.
#include "check.hpp"

#include "playplay/gfx/image.hpp"
#include "playplay/sched/sched.hpp"
#include "playplay/spot/spot.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>

#define CHECK_STR(a, b)                                                                            \
    do {                                                                                           \
        if (!(std::string(a) == std::string(b))) {                                                 \
            std::fprintf(stderr, "%s:%d: CHECK_STR failed: \"%s\" vs \"%s\"\n", __FILE__, __LINE__, \
                         std::string(a).c_str(), std::string(b).c_str());                          \
            ++playplay::check::failures;                                                           \
        }                                                                                          \
    } while (0)

using namespace playplay;
using namespace playplay::spot;
namespace ai = playplay::edit::ai;
namespace http = playplay::edit::http;
namespace fs = std::filesystem;

namespace {

void speech() {
    CHECK_STR(number_words(0), "zero");
    CHECK_STR(number_words(115), "one hundred fifteen");
    CHECK_STR(number_words(2'000'042), "two million forty-two");
    CHECK_STR(speakable("Only $1,250 today"), "Only one thousand two hundred fifty dollars today");
    CHECK_STR(speakable("$3.99"), "three dollars and ninety-nine cents");
    CHECK_STR(speakable("Doors open at 5:03 PM."), "Doors open at five oh three P M.");
    CHECK_STR(speakable("Starts 7pm, ends 10:30am"), "Starts seven P M, ends ten thirty A M");
    CHECK_STR(speakable("Kickoff at 7 o'clock"), "Kickoff at seven o'clock");
    CHECK_STR(speakable("Call 555-0123 now"), "Call five five five, zero one two three now");
    CHECK_STR(speakable("Call (555) 555-0199."), "Call five five five, five five five, zero one nine nine.");
    CHECK_STR(speakable("Save 50% off"), "Save fifty percent off");
    CHECK_STR(speakable("Rates near 6.5%"), "Rates near six point five percent");
    CHECK_STR(speakable("the 1st and 22nd"), "the first and twenty-second");
    CHECK_STR(speakable("Since 1998, into 2026"), "Since nineteen ninety-eight, into twenty twenty-six");
    CHECK_STR(speakable("100 Main St. and 5th Ave."), "one hundred Main Street and fifth Avenue");
    CHECK_STR(speakable("Anytown, VA 24000"), "Anytown, Virginia twenty-four thousand");
    CHECK_STR(speakable("VA loans"), "VA loans"); // no comma before it: left alone
    CHECK_STR(speakable("Visit www.example.com/deals today"), "Visit example dot com slash deals today");
    CHECK_STR(speakable("Fish & chips"), "Fish and chips");
    // already spoken form passes through
    const std::string spoken = "Doors open at five oh three P M.";
    CHECK_STR(speakable(spoken), spoken);
}

Brief sample_brief() {
    Brief b;
    b.kind = "ad";
    b.name = "Example Hardware";
    b.headline = "Everything for the spring garden";
    b.points = {"Seed and soil by the bag", "Free delivery over $50", "Open seven days"};
    b.action = "Come see us";
    b.contact = "555-0123";
    b.seconds = 15;
    b.mood = "warm";
    b.voice.engine = "auto";
    return b;
}

void scripts() {
    Brief b = sample_brief();
    CHECK(validate(b).empty());
    Script s = write_script(b);
    CHECK(s.scenes.size() == 5);
    CHECK_STR(s.scenes.front().headline, "Example Hardware");
    CHECK_STR(s.scenes.back().headline, "Come see us");
    CHECK_STR(s.scenes.back().sub, "555-0123");
    CHECK(s.scenes.back().narration == "Come see us. 555-0123.");
    CHECK(s.notes.empty());
    CHECK(s.written_by == "rules");

    // too many points for the time: the last ones are left out, with notes
    b.points = {"One two three four five six", "Seven eight nine ten eleven twelve", "A B C D E F G H I J",
                "K L M N O P Q R S T", "U V W X Y Z one two three four"};
    s = write_script(b);
    int words = 0;
    for (const auto& sc : s.scenes) words += count_words(sc.narration);
    CHECK(words <= word_budget(15));
    CHECK(!s.notes.empty());

    // a six-second spot is one scene
    b.seconds = 6;
    s = write_script(b);
    CHECK(s.scenes.size() == 1);

    // timing: the sum is the length, a voiced scene is never shorter than its voice
    b = sample_brief();
    s = write_script(b);
    auto t = scene_times(s, 15, {2.0, 1.2, 1.5, 1.0, 2.2});
    double sum = 0;
    for (double x : t) sum += x;
    CHECK(std::abs(sum - 15) < 1e-6);
    CHECK(t[0] >= 2.5 && t[4] >= 2.7);

    // the brief survives JSON
    Brief back = brief_from_json(to_json(sample_brief()));
    CHECK(json::dump(to_json(back)) == json::dump(to_json(sample_brief())));
    Brief bad = sample_brief();
    bad.name = " ";
    bad.seconds = 500;
    bad.mood = "loud";
    CHECK(validate(bad).size() == 3);
    Brief kb = sample_brief();
    kb.voice.engine = "kokoro";
    kb.voice.name = "12";
    CHECK(validate(kb).empty());
    kb.voice.name = "af_heart";
    CHECK(validate(kb).size() == 1);
}

void model_writer() {
    auto s = script_from_reply("Sure! {\"scenes\":[{\"headline\":\"Fresh bread\",\"sub\":\"\",\"narration\":\"Fresh bread daily.\"}]} Enjoy");
    CHECK(s.has_value() && s->scenes.size() == 1 && s->scenes[0].headline == "Fresh bread");
    CHECK(!script_from_reply("no json here"));
    CHECK(!script_from_reply("{\"scenes\":[]}"));

    Brief b = sample_brief();
    b.writer = "model";
    auto req = script_request(b);
    CHECK(req.messages.size() == 1 && req.messages[0].text.find("Example Hardware") != std::string::npos);
    CHECK(req.system.find("never invent") != std::string::npos);

    ai::Settings set;
    set.anthropic_key = "test-key";
    ai::Harness h(set);
    h.set_runner([](const std::vector<std::string>&, const std::vector<std::string>&, const std::string&, int,
                    std::string* e) -> std::optional<std::string> {
        if (e) *e = "not here";
        return std::nullopt;
    });
    h.set_http([](const http::Request& q) {
        http::Response r;
        if (q.url.find("anthropic") != std::string::npos) {
            r.status = 200;
            r.body = R"({"content":[{"type":"text","text":"{\"scenes\":[{\"headline\":\"Spring is here\",\"sub\":\"Example Hardware\",\"narration\":\"Spring is here at Example Hardware.\"},{\"headline\":\"Come see us\",\"sub\":\"555-0123\",\"narration\":\"Come see us.\"}]}"}]})";
        } else {
            r.status = 500;
            r.body = "{}";
        }
        return r;
    });
    Script out = write_script(b, h);
    CHECK(out.scenes.size() == 2);
    CHECK(out.written_by.find("anthropic") != std::string::npos);

    // nobody answers: the rules write it, with a note
    ai::Harness dead(ai::Settings{});
    dead.set_runner([](const std::vector<std::string>&, const std::vector<std::string>&, const std::string&, int,
                       std::string* e) -> std::optional<std::string> {
        if (e) *e = "not here";
        return std::nullopt;
    });
    dead.set_http([](const http::Request&) {
        http::Response r;
        r.error = "refused";
        return r;
    });
    Script fb = write_script(b, dead);
    CHECK(fb.written_by == "rules" && !fb.notes.empty());
}

Audio tone(int rate, int channels, double seconds, double hz) {
    Audio a;
    a.rate = rate;
    a.channels = channels;
    auto n = std::size_t(seconds * rate);
    for (std::size_t i = 0; i < n; ++i)
        for (int c = 0; c < channels; ++c)
            a.samples.push_back(std::int16_t(10000 * std::sin(2 * 3.14159265 * hz * double(i) / rate)));
    return a;
}

void wavs() {
    Audio a = tone(22050, 1, 0.5, 440);
    std::string bytes = wav_bytes(a);
    auto back = parse_wav(bytes);
    CHECK(back && back->rate == 22050 && back->channels == 1 && back->samples == a.samples);
    // a streamed WAV says its data length is 0xFFFFFFFF
    std::string streamed = bytes;
    std::memset(&streamed[40], 0xFF, 4);
    auto s2 = parse_wav(streamed);
    CHECK(s2 && s2->samples.size() == a.samples.size());
    CHECK(!parse_wav("RIFF0000WAVEjunk"));
    Audio c = convert(a);
    CHECK(c.rate == 48000 && c.channels == 2);
    CHECK(std::abs(c.seconds() - 0.5) < 0.01);
}

double rms(const Audio& a, double from, double to) {
    auto i0 = std::size_t(from * a.rate) * std::size_t(a.channels);
    auto i1 = std::min(a.samples.size(), std::size_t(to * a.rate) * std::size_t(a.channels));
    double s = 0;
    for (std::size_t i = i0; i < i1; ++i) s += double(a.samples[i]) * a.samples[i];
    return i1 > i0 ? std::sqrt(s / double(i1 - i0)) : 0;
}

void music() {
    Audio a = compose("news", 15, 7);
    CHECK(a.rate == 48000 && a.channels == 2);
    CHECK(a.samples.size() == std::size_t(15 * 48000 * 2));
    int peak = 0;
    for (auto v : a.samples) peak = std::max(peak, std::abs(int(v)));
    CHECK(peak > 25000 && peak <= 29200);
    CHECK(rms(a, 2, 10) > 1500);
    CHECK(rms(a, 14.95, 15) < 400); // faded out at the end
    Audio again = compose("news", 15, 7);
    CHECK(again.samples == a.samples);
    Audio other = compose("news", 15, 8);
    CHECK(other.samples != a.samples);
    for (auto m : kMoods) {
        Audio x = compose(m, 6, 1);
        CHECK(x.samples.size() == std::size_t(6 * 48000 * 2));
        CHECK(rms(x, 1, 4) > 500);
        CHECK(mood_tempo(m) >= 50 && mood_tempo(m) <= 140);
    }
}

/// A stand-in for espeak-ng and piper: answers with a tone as long as the words.
struct FakeVoice {
    std::vector<std::vector<std::string>> argvs;
    std::vector<std::string> inputs;
    bool fail = false;
    ai::Runner runner() {
        return [this](const std::vector<std::string>& argv, const std::vector<std::string>&, const std::string& in,
                      int, std::string* err) -> std::optional<std::string> {
            argvs.push_back(argv);
            inputs.push_back(in);
            if (fail) {
                if (err) *err = "command not found";
                return std::nullopt;
            }
            if (argv[0] == "sherpa-onnx-offline-tts") {
                // the words are its last argument; it writes the WAV it is told to
                std::string out;
                for (const auto& a : argv)
                    if (a.rfind("--output-filename=", 0) == 0) out = a.substr(18);
                Audio a = tone(24000, 1, 0.3 * count_words(argv.back()), 240);
                std::ofstream(out, std::ios::binary) << wav_bytes(a);
                return std::string("sample=1, progress=1\n");
            }
            double secs = 0.3 * count_words(in);
            if (argv[0] == "piper") {
                Audio a = tone(22050, 1, secs, 200);
                return std::string(reinterpret_cast<const char*>(a.samples.data()), a.samples.size() * 2);
            }
            return wav_bytes(tone(22050, 1, secs, 220));
        };
    }
};

void voices() {
    FakeVoice fv;
    Voice v;
    v.name = "en-us";
    v.speed = 1.2;
    Spoken sp = speak("Come see us today.", v, fv.runner());
    CHECK(sp.ok && sp.engine == "espeak");
    CHECK(std::abs(sp.audio.seconds() - 1.2) < 0.02);
    CHECK(fv.argvs.size() == 1 && fv.argvs[0][0] == "espeak-ng");
    // the words go on stdin, never on the command line
    for (const auto& a : fv.argvs[0]) CHECK(a.find("Come") == std::string::npos);
    CHECK(fv.inputs[0] == "Come see us today.\n");
    CHECK(std::find(fv.argvs[0].begin(), fv.argvs[0].end(), "198") != fv.argvs[0].end()); // 165 wpm x 1.2

    v.model = "/voices/en_US-test.onnx";
    sp = speak("Hello there.", v, fv.runner());
    CHECK(sp.ok && sp.engine == "piper");
    CHECK(fv.argvs.back()[0] == "piper");

    FakeVoice none;
    none.fail = true;
    Voice e;
    e.engine = "espeak";
    sp = speak("Hello.", e, none.runner());
    CHECK(!sp.ok && sp.error.find("espeak-ng") != std::string::npos);
    e.engine = "none";
    CHECK(!speak("Hello.", e, none.runner()).ok);

    // Kokoro: its voice files in a folder, the words after "--"
    namespace fs = std::filesystem;
    fs::path kd = fs::temp_directory_path() / ("test-kokoro-" + std::to_string(::getpid()));
    fs::create_directories(kd / "espeak-ng-data");
    Voice k;
    k.engine = "kokoro";
    k.model = kd.string();
    sp = speak("Hello there.", k, fv.runner());
    CHECK(!sp.ok && sp.error.find("Kokoro voice files") != std::string::npos);
    for (const char* f : {"model.onnx", "voices.bin", "tokens.txt"}) std::ofstream(kd / f) << "x";
    k.name = "3";
    k.speed = 1.25;
    sp = speak("Hello there, neighbours.", k, fv.runner());
    CHECK(sp.ok && sp.engine == "kokoro");
    CHECK(std::abs(sp.audio.seconds() - 0.9) < 0.02);
    const auto& ka = fv.argvs.back();
    CHECK(ka[0] == "sherpa-onnx-offline-tts");
    CHECK(ka[ka.size() - 2] == "--" && ka.back() == "Hello there, neighbours.");
    CHECK(std::find(ka.begin(), ka.end(), "--sid=3") != ka.end());
    CHECK(std::find(ka.begin(), ka.end(), "--kokoro-length-scale=0.800") != ka.end());
    CHECK(std::none_of(ka.begin(), ka.end(), [](const std::string& a) { return a.rfind("--kokoro-lexicon", 0) == 0; }));
    // words that look like an option still come after "--"
    auto odd = kokoro_argv(kd.string(), k, "--help me", "/tmp/x.wav");
    CHECK(odd.size() > 2 && odd[odd.size() - 2] == "--");
    // the temporary WAV is gone afterwards
    std::string wav;
    for (const auto& a : ka)
        if (a.rfind("--output-filename=", 0) == 0) wav = a.substr(18);
    CHECK(!wav.empty() && !fs::exists(fs::path(wav).parent_path()));
    // Kokoro 1.0 gets its lexicon; a speaker that isn't a number is refused
    std::ofstream(kd / "lexicon-us-en.txt") << "x";
    auto lx = kokoro_argv(kd.string(), k, "Hi.", "/tmp/x.wav");
    CHECK(std::any_of(lx.begin(), lx.end(), [](const std::string& a) { return a.rfind("--kokoro-lexicon=", 0) == 0; }));
    k.name = "af_heart";
    CHECK(kokoro_argv(kd.string(), k, "Hi.", "/tmp/x.wav").empty());
    // a missing engine fails on its own, without falling back
    k.name.clear();
    sp = speak("Hello.", k, none.runner());
    CHECK(!sp.ok && sp.error.find("kokoro") == 0);
    fs::remove_all(kd);
}

void mixing() {
    Audio bed = tone(48000, 2, 6, 110);
    Audio voice = tone(48000, 2, 2, 300);
    Audio m = mix(bed, {voice}, {2.0}, -18, "strong", 6);
    CHECK(std::abs(m.seconds() - 6) < 1e-6);
    // with the voice playing, the bed is well down, so the mix is mostly voice;
    // before it, the bed alone at -18 dB
    double bed_only = rms(m, 0.5, 1.5);
    CHECK(bed_only > 700 && bed_only < 1100); // 10000 / sqrt(2) at -18 dB is about 890
    Audio voice_only = mix({}, {voice}, {2.0}, -18, "strong", 6);
    double with_bed = rms(m, 2.6, 3.6), without = rms(voice_only, 2.6, 3.6);
    CHECK(std::abs(with_bed - without) < without * 0.1);
    CHECK(duck_db("off") == 0 && duck_db("strong") < duck_db("light"));
}

std::string slurp(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

void job() {
    if (gfx::default_font_path().empty()) {
        std::puts("skip: no font for the scene pictures");
        return;
    }
    char tmpl[] = "/tmp/test_spot_XXXXXX";
    CHECK(mkdtemp(tmpl) != nullptr);
    const std::string dir = std::string(tmpl) + "/garden";
    FakeVoice fv;

    Job j(dir, sample_brief());
    CHECK(j.info(Stage::Material).state == State::Done);
    CHECK(j.info(Stage::Script).state == State::Ready);
    CHECK(j.info(Stage::Voice).state == State::Blocked);
    CHECK(j.run_all(nullptr, fv.runner()));
    for (int i = 0; i <= int(Stage::Finish); ++i) CHECK(j.info(Stage(i)).state == State::Done);
    CHECK(j.info(Stage::Review).state == State::Waiting);
    CHECK(j.info(Stage::Airing).state == State::Blocked);
    const int scenes = int(j.script().scenes.size());
    CHECK(scenes == 5);
    for (int i = 0; i < scenes; ++i) {
        CHECK(fs::exists(j.scene_path(i)));
        CHECK(fs::exists(j.voice_path(i)));
        CHECK(j.voice_seconds(i) > 0.5);
    }
    // the picture is the aspect's size
    auto img = gfx::load_png(j.scene_path(0));
    CHECK(img.width == 1920 && img.height == 1080);
    // the voice spoke what the announcer says, not what is written
    bool heard_number = false;
    for (const auto& in : fv.inputs) heard_number |= in.find("five five five, zero one two three") != std::string::npos;
    CHECK(heard_number);

    auto mixed = load_wav(j.mix_path());
    CHECK(mixed && std::abs(mixed->seconds() - 15) < 0.01);
    std::string err;
    auto p = edit::load_project(j.project_path(), &err);
    CHECK(p.has_value());
    if (p) {
        CHECK(p->title == "Example Hardware");
        CHECK(p->tracks[0].clips.size() == std::size_t(scenes));
        CHECK(p->tracks[3].clips.size() == std::size_t(scenes));
        CHECK(p->tracks[4].clips.size() == 1);
        CHECK(p->tracks[4].clips[0].volume.size() > 2); // the bed dips under the voice
        CHECK(p->duration() == 15 * edit::kSecond);
        CHECK(p->markers.size() == std::size_t(scenes));
    }
    double sum = 0;
    for (double t : j.times()) sum += t;
    CHECK(std::abs(sum - 15) < 1e-6);

    // a saved job opens as it was
    auto again = Job::open(dir, &err);
    CHECK(again.has_value());
    if (again) {
        for (int i = 0; i < kStageCount; ++i) CHECK(again->info(Stage(i)).state == j.info(Stage(i)).state);
    }

    // review and air
    CHECK(j.approve("Producer"));
    CHECK(j.info(Stage::Review).state == State::Done);
    const std::string sched_file = std::string(tmpl) + "/schedule.txt";
    CHECK(j.air(sched_file, &err));
    CHECK(j.info(Stage::Airing).state == State::Done);
    auto loaded = sched::load_text(slurp(sched_file));
    CHECK(loaded.has_value());
    if (loaded) {
        const auto* a = loaded->library.find("spot-example-hardware");
        CHECK(a != nullptr);
        if (a) CHECK(a->length == 15000 && a->category == "ad" && a->folder == "spots");
    }

    // a new mood: only the music and what follows go stale
    Brief b = j.brief();
    b.mood = "upbeat";
    j.set_brief(b);
    CHECK(j.info(Stage::Script).state == State::Done);
    CHECK(j.info(Stage::Voice).state == State::Done);
    CHECK(j.info(Stage::Look).state == State::Done);
    CHECK(j.info(Stage::Music).state == State::Stale);
    CHECK(j.info(Stage::Finish).state == State::Blocked);
    CHECK(j.info(Stage::Review).state == State::Blocked);
    fv.argvs.clear();
    CHECK(j.run_all(nullptr, fv.runner()));
    CHECK(fv.argvs.empty()); // the voice wasn't needed again
    // the approval was for the old mix
    CHECK(j.info(Stage::Review).state == State::Void);
    CHECK(!j.air(sched_file, &err));
    CHECK(j.approve("Producer"));
    CHECK(j.info(Stage::Airing).state == State::Stale); // the schedule has the earlier version

    // a hand edit to one scene: voice and look go stale, music doesn't
    Script s = j.script();
    s.scenes[1].narration = "Seed and soil, by the bag or by the truck.";
    j.set_script(s);
    CHECK(j.info(Stage::Script).state == State::Done);
    CHECK(j.info(Stage::Voice).state == State::Stale);
    CHECK(j.info(Stage::Look).state == State::Stale);
    CHECK(j.info(Stage::Music).state == State::Done);

    // nothing on the system can speak: the spot goes out without narration
    FakeVoice mute;
    mute.fail = true;
    CHECK(j.run(Stage::Voice, nullptr, mute.runner()));
    CHECK(j.info(Stage::Voice).note.find("no narration") != std::string::npos);
    CHECK(j.run_all(nullptr, mute.runner()));
    // but an engine asked for by name must be there
    b = j.brief();
    b.voice.engine = "espeak";
    j.set_brief(b);
    CHECK(!j.run(Stage::Voice, nullptr, mute.runner()));
    CHECK(j.info(Stage::Voice).state == State::Failed);

    // a brief that can't be made blocks everything after it
    b.name = "";
    j.set_brief(b);
    CHECK(j.info(Stage::Material).state == State::Blocked);
    CHECK(j.info(Stage::Script).state == State::Blocked);
    CHECK(!j.run(Stage::Script));

    fs::remove_all(tmpl);
}

void looks() {
    if (gfx::default_font_path().empty()) return;
    char tmpl[] = "/tmp/test_spot_look_XXXXXX";
    CHECK(mkdtemp(tmpl) != nullptr);
    Brief b = sample_brief();
    Scene s{"A headline long enough that it has to wrap onto a second line on screen", "And a sub line", ""};
    for (auto aspect : kAspects) {
        for (auto layout : kLayouts) {
            b.aspect = std::string(aspect);
            b.look.layout = std::string(layout);
            std::string path = std::string(tmpl) + "/s.png";
            std::string err;
            CHECK(draw_scene(path, s, b, 1, 3, &err));
            auto im = gfx::load_png(path);
            auto [w, h] = frame_size(aspect);
            CHECK(int(im.width) == w && int(im.height) == h);
        }
    }
    fs::remove_all(tmpl);
    CHECK_STR(slug("Joe's Café & Grill!"), "joe-s-caf-grill");
    CHECK(fingerprint("a") != fingerprint("b") && fingerprint("a").size() == 16);
}

} // namespace

int main() {
    speech();
    scripts();
    model_writer();
    wavs();
    music();
    voices();
    mixing();
    looks();
    job();
    CHECK_DONE();
}
