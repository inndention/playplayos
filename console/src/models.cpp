// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Speech model downloads: fetch to a hidden part file, check the pinned
// hash, then move into place (Kokoro packs are unpacked first).
#include "playplay/console/models.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace playplay::console {

namespace fs = std::filesystem;

namespace {

const std::vector<std::string> kVoices10 = {
    "af_alloy", "af_aoede",  "af_bella", "af_heart", "af_jessica", "af_kore",   "af_nicole", "af_nova",
    "af_river", "af_sarah",  "af_sky",   "am_adam",  "am_echo",    "am_eric",   "am_fenrir", "am_liam",
    "am_michael", "am_onyx", "am_puck",  "am_santa", "bf_alice",   "bf_emma",   "bf_isabella", "bf_lily",
    "bm_daniel", "bm_fable", "bm_george", "bm_lewis"};

const std::vector<std::string> kVoices019 = {"af",       "af_bella",    "af_nicole", "af_sarah",
                                             "af_sky",   "am_adam",     "am_michael", "bf_emma",
                                             "bf_isabella", "bm_george", "bm_lewis"};

ModelInfo whisper(const std::string& name, const std::string& label, const std::string& sha1, std::int64_t mib) {
    ModelInfo m;
    m.id = "whisper-" + name;
    m.kind = "whisper";
    m.label = label;
    m.url = "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-" + name + ".bin";
    m.hash = sha1;
    m.hash_kind = "sha1";
    m.file = "ggml-" + name + ".bin";
    m.bytes = mib * 1024 * 1024;
    return m;
}

bool is_hex(const std::string& s, std::size_t n) {
    return s.size() == n && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

} // namespace

const std::vector<ModelInfo>& model_catalog() {
    static const std::vector<ModelInfo> c = [] {
        std::vector<ModelInfo> v;
        // whisper.cpp v1.9.6, models/README.md
        v.push_back(whisper("tiny.en", "Whisper tiny, English (quickest)", "c78c86eb1a8faa21b369bcd33207cc90d64ae9df", 75));
        v.push_back(whisper("base.en", "Whisper base, English", "137c40403d78fd54d454da0f9bd998f78703390c", 142));
        v.push_back(whisper("small.en", "Whisper small, English (good captions)",
                            "db8a495a91d927739e50b3fc1cc4c6b8f6c2d022", 466));
        v.push_back(whisper("small", "Whisper small, many languages", "55356645c2b361a969dfd0ef2c5a50d530afd8d5", 466));
        v.push_back(whisper("large-v3-turbo-q5_0", "Whisper large v3 turbo (best, slower)",
                            "e050f7970618a659205450ad97eb95a18d69c9ee", 547));
        // sherpa-onnx's tts-models release
        ModelInfo k;
        k.id = "kokoro-en";
        k.kind = "kokoro";
        k.label = "Kokoro English voices (11)";
        k.url = "https://github.com/k2-fsa/sherpa-onnx/releases/download/tts-models/kokoro-en-v0_19.tar.bz2";
        k.hash = "912804855a04745fa77a30be545b3f9a5d15c4d66db00b88cbcd4921df605ac7";
        k.hash_kind = "sha256";
        k.file = "kokoro-en-v0_19";
        k.bytes = 319625534;
        k.voices = kVoices019;
        v.push_back(k);
        ModelInfo k1;
        k1.id = "kokoro-1.0";
        k1.kind = "kokoro";
        k1.label = "Kokoro 1.0 voices (28 English, more languages)";
        k1.url = "https://github.com/k2-fsa/sherpa-onnx/releases/download/tts-models/kokoro-multi-lang-v1_0.tar.bz2";
        k1.hash = "60703707bc05ccd48d60e1eb723f38b07d6e474795a0b6a588d7220400e0f7a4";
        k1.hash_kind = "sha256";
        k1.file = "kokoro-multi-lang-v1_0";
        k1.bytes = 349886476;
        k1.voices = kVoices10;
        v.push_back(k1);
        return v;
    }();
    return c;
}

std::string models_dir() {
    if (const char* d = std::getenv("PLAYPLAY_MODELS"); d && *d)
        return d;
    return "/var/lib/playplay/models";
}

ModelStore::ModelStore(std::string dir, std::vector<ModelInfo> catalog, Fetch fetch, edit::ai::Runner run)
    : dir_(std::move(dir)), catalog_(std::move(catalog)), fetch_(fetch ? std::move(fetch) : Fetch(&curl_fetch)),
      run_(std::move(run)) {}

ModelStore::~ModelStore() {
    cancel();
    wait();
}

const ModelInfo* ModelStore::find(const std::string& id) const {
    for (const auto& m : catalog_)
        if (m.id == id)
            return &m;
    return nullptr;
}

ModelStore::Status ModelStore::status(const std::string& id) const {
    const ModelInfo* m = find(id);
    Status s;
    if (!m)
        return s;
    {
        std::lock_guard lk(mu_);
        if (auto it = busy_.find(id); it != busy_.end()) {
            s = it->second;
            if (s.state == Status::State::Downloading && id == current_ && m->bytes > 0) {
                struct stat st {};
                if (::stat(part_.c_str(), &st) == 0)
                    s.progress = std::clamp(double(st.st_size) / double(m->bytes), 0.0, 0.999);
            }
            if (s.state != Status::State::Failed)
                return s;
        }
    }
    std::error_code ec;
    const bool there = m->kind == "whisper" ? fs::is_regular_file(fs::path(dir_) / "whisper" / m->file, ec)
                                            : kokoro_pack() == m->id;
    if (there) {
        s.state = Status::State::Installed;
        s.note.clear();
    }
    return s;
}

void ModelStore::set(const std::string& id, Status::State st, const std::string& note) {
    std::lock_guard lk(mu_);
    Status& s = busy_[id];
    s.state = st;
    s.note = note;
}

bool ModelStore::get(const std::string& id, std::string* error) {
    auto fail = [&](const std::string& e) {
        if (error)
            *error = e;
        return false;
    };
    const ModelInfo* m = find(id);
    if (!m)
        return fail("no speech model called " + id);
    if (m->url.rfind("https://", 0) != 0)
        return fail("that model has no https address");
    if (!is_hex(m->hash, m->hash_kind == "sha1" ? 40 : 64))
        return fail("that model has no pinned hash");
    if (status(id).state == Status::State::Installed)
        return fail(m->label + " is already installed");
    std::lock_guard lk(mu_);
    if (!current_.empty())
        return fail("another model is downloading");
    if (thread_.joinable())
        thread_.join();
    current_ = id;
    part_ = dir_ + "/." + id + ".part";
    busy_[id] = Status{Status::State::Downloading, 0, {}};
    stop_ = false;
    thread_ = std::thread([this, mm = *m] { work(mm); });
    return true;
}

void ModelStore::cancel() { stop_ = true; }

void ModelStore::wait() {
    std::thread t;
    {
        std::lock_guard lk(mu_);
        t.swap(thread_);
    }
    if (t.joinable())
        t.join();
}

void ModelStore::work(ModelInfo m) {
    std::error_code ec;
    std::string part;
    {
        std::lock_guard lk(mu_);
        part = part_;
    }
    auto done = [&](Status::State s, const std::string& note) {
        fs::remove(part, ec);
        {
            std::lock_guard lk(mu_);
            current_.clear();
            if (s == Status::State::Installed || (s == Status::State::Missing && note.empty()))
                busy_.erase(m.id);
            else
                busy_[m.id] = Status{s, 0, note};
        }
    };
    fs::create_directories(dir_, ec);
    fs::remove(part, ec);
    std::string err;
    if (!fetch_(m.url, part, stop_, &err)) {
        done(stop_ ? Status::State::Missing : Status::State::Failed, stop_ ? std::string() : "download failed: " + err);
        return;
    }
    if (stop_) {
        done(Status::State::Missing, {});
        return;
    }
    set(m.id, Status::State::Checking);
    auto sum = run_({m.hash_kind == "sha1" ? "sha1sum" : "sha256sum", "--", part}, {}, {}, 600000, &err);
    const std::string got = sum ? sum->substr(0, sum->find(' ')) : std::string();
    if (got != m.hash) {
        done(Status::State::Failed, sum ? "the download doesn't match its pinned hash" : "couldn't check it: " + err);
        return;
    }
    set(m.id, Status::State::Installing);
    if (m.kind == "whisper") {
        const fs::path d = fs::path(dir_) / "whisper";
        fs::create_directories(d, ec);
        fs::rename(part, d / m.file, ec);
        done(ec ? Status::State::Failed : Status::State::Installed, ec ? "couldn't put it in " + d.string() : "");
        return;
    }
    // Kokoro: unpack beside the one in use, check it, then swap them.
    const fs::path un = fs::path(dir_) / (".unpack-" + m.id);
    fs::remove_all(un, ec);
    fs::create_directories(un, ec);
    if (!run_({"tar", "-xjf", part, "-C", un.string(), "--no-same-owner", "--no-same-permissions"}, {}, {}, 600000,
              &err)) {
        fs::remove_all(un, ec);
        done(Status::State::Failed, "couldn't unpack it: " + err);
        return;
    }
    const fs::path pack = un / m.file;
    for (const char* f : {"model.onnx", "voices.bin", "tokens.txt"})
        if (!fs::is_regular_file(pack / f, ec)) {
            fs::remove_all(un, ec);
            done(Status::State::Failed, std::string("the pack has no ") + f);
            return;
        }
    {
        std::FILE* f = std::fopen((pack / ".playplay-pack").c_str(), "w");
        if (f) {
            std::fputs(m.id.c_str(), f);
            std::fclose(f);
        }
    }
    const fs::path live = fs::path(dir_) / "kokoro";
    const fs::path old = fs::path(dir_) / (".old-kokoro-" + std::to_string(now_ms()));
    if (fs::exists(live, ec))
        fs::rename(live, old, ec);
    fs::rename(pack, live, ec);
    const bool ok = !ec;
    fs::remove_all(un, ec);
    fs::remove_all(old, ec);
    done(ok ? Status::State::Installed : Status::State::Failed, ok ? "" : "couldn't put it in " + live.string());
}

bool ModelStore::remove(const std::string& id, std::string* error) {
    const ModelInfo* m = find(id);
    std::error_code ec;
    if (!m || status(id).state != Status::State::Installed) {
        if (error)
            *error = "that model isn't installed";
        return false;
    }
    if (m->kind == "whisper")
        fs::remove(fs::path(dir_) / "whisper" / m->file, ec);
    else
        fs::remove_all(fs::path(dir_) / "kokoro", ec);
    if (ec && error)
        *error = "couldn't remove it: " + ec.message();
    return !ec;
}

std::vector<std::string> ModelStore::whisper_files() const {
    std::vector<std::pair<std::int64_t, std::string>> got;
    std::error_code ec;
    for (const auto& m : catalog_)
        if (m.kind == "whisper" && fs::is_regular_file(fs::path(dir_) / "whisper" / m.file, ec))
            got.emplace_back(m.bytes, m.file);
    std::sort(got.begin(), got.end());
    std::vector<std::string> out;
    for (auto& g : got)
        out.push_back(g.second);
    return out;
}

std::string ModelStore::whisper_model(const std::string& wanted) const {
    const auto files = whisper_files();
    if (files.empty())
        return {};
    const fs::path d = fs::path(dir_) / "whisper";
    if (std::find(files.begin(), files.end(), wanted) != files.end())
        return (d / wanted).string();
    for (auto it = files.rbegin(); it != files.rend(); ++it)
        if (it->find(".en.") != std::string::npos)
            return (d / *it).string();
    return (d / files.back()).string();
}

std::string ModelStore::kokoro_pack() const {
    std::FILE* f = std::fopen((fs::path(dir_) / "kokoro" / ".playplay-pack").c_str(), "r");
    if (!f)
        return {};
    char b[64] = {};
    const std::size_t n = std::fread(b, 1, sizeof b - 1, f);
    std::fclose(f);
    std::string id(b, n);
    return find(id) ? id : std::string();
}

std::vector<std::string> ModelStore::kokoro_voices() const {
    const ModelInfo* m = find(kokoro_pack());
    return m ? m->voices : std::vector<std::string>();
}

bool ModelStore::curl_fetch(const std::string& url, const std::string& path, const std::atomic<bool>& stop,
                            std::string* error) {
    std::vector<std::string> args = {"curl",   "-fsSL",      "--proto",    "=https", "--proto-redir", "=https",
                                     "--retry", "3",         "--connect-timeout", "20", "-o", path, "--", url};
    std::vector<char*> argv;
    for (auto& a : args)
        argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    if (::posix_spawnp(&pid, "curl", nullptr, nullptr, argv.data(), environ) != 0) {
        if (error)
            *error = "curl isn't installed";
        return false;
    }
    int st = 0;
    for (;;) {
        const pid_t r = ::waitpid(pid, &st, WNOHANG);
        if (r == pid)
            break;
        if (r < 0 && errno != EINTR) {
            if (error)
                *error = "lost track of curl";
            return false;
        }
        if (stop) {
            ::kill(pid, SIGTERM);
            ::waitpid(pid, &st, 0);
            if (error)
                *error = "cancelled";
            return false;
        }
        ::usleep(200000);
    }
    if (WIFEXITED(st) && WEXITSTATUS(st) == 0)
        return true;
    if (error)
        *error = WIFEXITED(st) ? "curl stopped with code " + std::to_string(WEXITSTATUS(st)) : "curl was stopped";
    return false;
}

} // namespace playplay::console
