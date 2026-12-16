// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Speech model downloads: the pinned catalog, a download that matches its
// hash goes in place, one that doesn't never does, a Kokoro pack is
// unpacked and swapped in, and cancelling leaves nothing behind. The
// "download" is a local file (tests never go on the network); hashing and
// unpacking use the real sha1sum, sha256sum and tar.
#include "check.hpp"
#include "playplay/console/models.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <unistd.h>

using namespace playplay::console;
namespace fs = std::filesystem;

namespace {

std::string sh_out(const std::string& cmd) {
    std::unique_ptr<FILE, int (*)(FILE*)> f(popen(cmd.c_str(), "r"), pclose);
    std::string out;
    char b[256];
    while (f && std::fgets(b, sizeof b, f.get()))
        out += b;
    return out;
}

std::string hash_of(const std::string& tool, const std::string& path) {
    std::string s = sh_out(tool + " '" + path + "'");
    return s.substr(0, s.find(' '));
}

void catalog_is_pinned() {
    const auto& c = model_catalog();
    CHECK(c.size() >= 6);
    int whisper = 0, kokoro = 0;
    for (const auto& m : c) {
        CHECK(m.url.rfind("https://", 0) == 0);
        CHECK(m.hash.size() == (m.hash_kind == "sha1" ? 40u : 64u));
        CHECK(m.hash.find_first_not_of("0123456789abcdef") == std::string::npos);
        CHECK(m.bytes > 0 && !m.file.empty() && !m.label.empty());
        if (m.kind == "whisper") {
            ++whisper;
            CHECK(m.file.rfind("ggml-", 0) == 0 && m.url.find(m.file) != std::string::npos);
        } else {
            ++kokoro;
            CHECK(m.kind == "kokoro" && !m.voices.empty());
        }
    }
    CHECK(whisper >= 4 && kokoro == 2);
}

struct Fixture {
    fs::path root = fs::temp_directory_path() / ("test-models-" + std::to_string(::getpid()));
    fs::path src = root / "src";
    fs::path dir = root / "models";
    int fetches = 0;
    bool slow = false;
    Fixture() { fs::create_directories(src); }
    ~Fixture() { fs::remove_all(root); }
    /// "Downloads" by copying the file the address names from src/.
    ModelStore::Fetch fetch() {
        return [this](const std::string& url, const std::string& path, const std::atomic<bool>& stop,
                      std::string* err) {
            ++fetches;
            std::ifstream in(src / url.substr(url.rfind('/') + 1), std::ios::binary);
            if (!in) {
                *err = "404";
                return false;
            }
            std::ofstream out(path, std::ios::binary);
            out << in.rdbuf();
            out.flush();
            for (int i = 0; slow && i < 200; ++i) {
                if (stop) {
                    *err = "cancelled";
                    return false;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return true;
        };
    }
};

void whisper_download() {
    Fixture fx;
    std::ofstream(fx.src / "ggml-test.en.bin") << "lmgg pretend weights";
    ModelInfo m;
    m.id = "whisper-test.en";
    m.kind = "whisper";
    m.label = "Whisper test";
    m.url = "https://example.org/ggml-test.en.bin";
    m.hash = hash_of("sha1sum", (fx.src / "ggml-test.en.bin").string());
    m.hash_kind = "sha1";
    m.file = "ggml-test.en.bin";
    m.bytes = 20;
    ModelInfo bad = m;
    bad.id = "whisper-bad";
    bad.file = "ggml-bad.bin";
    bad.url = "https://example.org/ggml-test.en.bin";
    bad.hash = std::string(40, '0');
    ModelInfo plain = m;
    plain.id = "whisper-plain";
    plain.url = "http://example.org/ggml-test.en.bin";

    ModelStore st(fx.dir.string(), {m, bad, plain}, fx.fetch());
    CHECK(st.status(m.id).state == ModelStore::Status::State::Missing);
    CHECK(st.whisper_model("").empty());
    std::string err;
    CHECK(!st.get("nope", &err));
    CHECK(!st.get(plain.id, &err) && err.find("https") != std::string::npos);

    CHECK(st.get(m.id, &err));
    st.wait();
    CHECK(st.status(m.id).state == ModelStore::Status::State::Installed);
    CHECK(fs::is_regular_file(fx.dir / "whisper" / "ggml-test.en.bin"));
    CHECK(!fs::exists(fx.dir / ".whisper-test.en.part"));
    CHECK(st.whisper_model("") == (fx.dir / "whisper" / "ggml-test.en.bin").string());
    CHECK(!st.get(m.id, &err)); // already there

    // a download that doesn't match its hash never goes in place
    CHECK(st.get(bad.id, &err));
    st.wait();
    auto s = st.status(bad.id);
    CHECK(s.state == ModelStore::Status::State::Failed && s.note.find("hash") != std::string::npos);
    CHECK(!fs::exists(fx.dir / "whisper" / "ggml-bad.bin"));
    CHECK(!fs::exists(fx.dir / ".whisper-bad.part"));

    CHECK(st.remove(m.id, &err));
    CHECK(st.status(m.id).state == ModelStore::Status::State::Missing);
    CHECK(!st.remove(m.id, &err));
}

void kokoro_pack() {
    Fixture fx;
    const fs::path stage = fx.root / "stage" / "kokoro-test";
    fs::create_directories(stage / "espeak-ng-data");
    for (const char* f : {"model.onnx", "voices.bin", "tokens.txt"})
        std::ofstream(stage / f) << f;
    CHECK(std::system(("tar -cjf '" + (fx.src / "kokoro-test.tar.bz2").string() + "' -C '" +
                       (fx.root / "stage").string() + "' kokoro-test")
                          .c_str()) == 0);
    ModelInfo k;
    k.id = "kokoro-test";
    k.kind = "kokoro";
    k.label = "Kokoro test";
    k.url = "https://example.org/kokoro-test.tar.bz2";
    k.hash = hash_of("sha256sum", (fx.src / "kokoro-test.tar.bz2").string());
    k.hash_kind = "sha256";
    k.file = "kokoro-test";
    k.bytes = 1000;
    k.voices = {"af", "am_adam"};
    ModelInfo empty = k;
    empty.id = "kokoro-empty";
    empty.file = "not-in-the-archive";

    ModelStore st(fx.dir.string(), {k, empty}, fx.fetch());
    std::string err;
    CHECK(st.kokoro_pack().empty() && st.kokoro_voices().empty());
    CHECK(st.get(k.id, &err));
    st.wait();
    CHECK(st.status(k.id).state == ModelStore::Status::State::Installed);
    CHECK(fs::is_regular_file(fx.dir / "kokoro" / "model.onnx"));
    CHECK(fs::is_directory(fx.dir / "kokoro" / "espeak-ng-data"));
    CHECK(st.kokoro_pack() == k.id && st.kokoro_voices().size() == 2);

    // a pack without its files is refused, and the one in use stays
    CHECK(st.get(empty.id, &err));
    st.wait();
    CHECK(st.status(empty.id).state == ModelStore::Status::State::Failed);
    CHECK(st.kokoro_pack() == k.id);
    for (const auto& e : fs::directory_iterator(fx.dir))
        CHECK(e.path().filename().string()[0] != '.'); // no part files or unpack folders left

    CHECK(st.remove(k.id, &err));
    CHECK(!fs::exists(fx.dir / "kokoro") && st.kokoro_pack().empty());
}

void cancelling() {
    Fixture fx;
    fx.slow = true;
    std::ofstream(fx.src / "ggml-slow.bin") << "slow";
    ModelInfo m;
    m.id = "whisper-slow";
    m.kind = "whisper";
    m.label = "slow";
    m.url = "https://example.org/ggml-slow.bin";
    m.hash = hash_of("sha1sum", (fx.src / "ggml-slow.bin").string());
    m.hash_kind = "sha1";
    m.file = "ggml-slow.bin";
    m.bytes = 8;
    ModelStore st(fx.dir.string(), {m}, fx.fetch());
    std::string err;
    CHECK(st.get(m.id, &err));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(st.status(m.id).state == ModelStore::Status::State::Downloading);
    CHECK(st.status(m.id).progress > 0.4); // 4 of 8 bytes
    CHECK(!st.get(m.id, &err));             // one at a time
    st.cancel();
    st.wait();
    CHECK(st.status(m.id).state == ModelStore::Status::State::Missing);
    CHECK(!fs::exists(fx.dir / ".whisper-slow.part"));
    CHECK(!fs::exists(fx.dir / "whisper" / "ggml-slow.bin"));
}

} // namespace

int main() {
    catalog_is_pinned();
    whisper_download();
    kokoro_pack();
    cancelling();
    CHECK_DONE();
}
