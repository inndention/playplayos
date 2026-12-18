// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Speech models: the Whisper models FFmpeg's whisper filter transcribes
// with, and the Kokoro voices sherpa-onnx speaks with. None ship in the
// image. Settings downloads one when the operator asks, from a pinned
// address, checks it against the hash pinned beside it, and only then puts
// it in place, so a half-downloaded or altered file is never used.
//
//   <dir>/whisper/ggml-<name>.bin    one file per model
//   <dir>/kokoro/                    the one Kokoro pack in use
//
// A download runs on a thread of its own; the window reads its progress.
#pragma once
#include "playplay/edit/ai.hpp"
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace playplay::console {

struct ModelInfo {
    std::string id;     ///< "whisper-base.en", "kokoro-en"
    std::string kind;   ///< "whisper" or "kokoro"
    std::string label;  ///< what Settings shows
    std::string url;    ///< https only
    std::string hash;   ///< hex, of the downloaded file
    std::string hash_kind; ///< "sha1" or "sha256"
    std::string file;   ///< whisper: the model file's name; kokoro: the archive's top folder
    std::int64_t bytes = 0; ///< the download's size, for progress
    std::vector<std::string> voices; ///< kokoro: speaker names by number
};

/// The models Settings offers, pinned: whisper.cpp v1.9.6's published
/// hashes, and sherpa-onnx's Kokoro packs.
const std::vector<ModelInfo>& model_catalog();

/// /var/lib/playplay/models, or $PLAYPLAY_MODELS.
std::string models_dir();

class ModelStore {
  public:
    struct Status {
        enum class State { Missing, Downloading, Checking, Installing, Installed, Failed };
        State state = State::Missing;
        double progress = 0; ///< 0 to 1 while downloading
        std::string note;    ///< why it failed
    };
    /// Fetches `url` to `path`; returns false with `error` set. It should
    /// give up soon after `stop` turns true.
    using Fetch = std::function<bool(const std::string& url, const std::string& path, const std::atomic<bool>& stop,
                                     std::string* error)>;

    ModelStore(std::string dir, std::vector<ModelInfo> catalog, Fetch fetch = {},
               edit::ai::Runner run = edit::ai::run_command);
    ~ModelStore();
    ModelStore(const ModelStore&) = delete;
    ModelStore& operator=(const ModelStore&) = delete;

    const std::vector<ModelInfo>& catalog() const noexcept { return catalog_; }
    const ModelInfo* find(const std::string& id) const;
    Status status(const std::string& id) const;
    /// Starts downloading one model (one at a time). False with `error` set.
    bool get(const std::string& id, std::string* error);
    /// Stops the download in progress, if any.
    void cancel();
    /// Takes an installed model away. A Kokoro pack in use goes too.
    bool remove(const std::string& id, std::string* error);
    /// Waits for the download in progress to end (tests).
    void wait();

    /// Installed Whisper model files, smallest first.
    std::vector<std::string> whisper_files() const;
    /// The Whisper model to transcribe with: `wanted` (a file name) when it
    /// is installed, else the best English one installed, else any; "".
    std::string whisper_model(const std::string& wanted) const;
    /// The Kokoro pack in use ("" when none), and its speaker names.
    std::string kokoro_pack() const;
    std::vector<std::string> kokoro_voices() const;
    const std::string& dir() const noexcept { return dir_; }

    /// curl, over https only, with its progress read from the file's size.
    static bool curl_fetch(const std::string& url, const std::string& path, const std::atomic<bool>& stop,
                           std::string* error);

  private:
    void work(ModelInfo m);
    void set(const std::string& id, Status::State s, const std::string& note = {});
    std::string dir_;
    std::vector<ModelInfo> catalog_;
    Fetch fetch_;
    edit::ai::Runner run_;
    mutable std::mutex mu_;
    std::map<std::string, Status> busy_; ///< the download in progress, and ones that failed
    std::string current_;                ///< the id downloading now
    std::string part_;                   ///< its file, for progress
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

} // namespace playplay::console
