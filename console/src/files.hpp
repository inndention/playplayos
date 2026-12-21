// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The Files window's state: places on this box and on the mesh, the folder
// being looked at, the picked files, and the jobs that move them (copies,
// pulls from other nodes, sends to other nodes, ingest into the schedule's
// library). Listing other nodes and moving files run on their own threads,
// so the desktop never waits on a disk or the network.
#pragma once

#include "playplay/mesh/mesh.hpp"
#include "playplay/sched/sched.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace playplay::console::detail {

struct FileRow {
    std::string name;
    std::string path;      ///< as the place itself names it
    bool dir = false;
    std::uint64_t size = 0;
    std::int64_t mtime_ms = 0;
    std::string kind;      ///< folder, video, audio, image, text, project, other
};

struct Place {
    std::string name;
    std::string path;      ///< where it opens; "" on a node = its disks
    std::string peer;      ///< http://host:port of another node; "" = this box
    bool relay = false;    ///< the node is only reachable through the bridge
    std::string dropbox;   ///< where sends to it land
    bool mesh() const noexcept { return !peer.empty(); }
};

struct Transfer {
    enum class State : std::uint8_t { Waiting, Running, Done, Failed };
    std::uint64_t id = 0;
    std::string what;      ///< "Send promo.mp4 to Studio B"
    std::uint64_t done = 0, total = 0;
    State state = State::Waiting;
    std::string note;      ///< where it ended up, or what went wrong
};

/// Where the window starts and what it knows about the mesh.
struct FilesSetup {
    std::string home;         ///< empty = $HOME
    std::string media;        ///< where ingest copies to; empty = home/Media
    std::string spots;        ///< Spot Lab's folder, shown as a place
    std::string edits;        ///< Star Edit's folder, shown as a place
    std::string mesh_config;  ///< empty = /var/lib/playplay/mesh.conf
};

enum class SortBy : std::uint8_t { Name, Size, Date };

class Files {
  public:
    explicit Files(FilesSetup s);
    ~Files();
    Files(const Files&) = delete;
    Files& operator=(const Files&) = delete;

    // --- where we are ------------------------------------------------------------------
    std::vector<Place> places() const; ///< this box first, then the mesh's nodes
    const Place& place() const noexcept { return place_; }
    const std::string& dir() const noexcept { return dir_; }
    const std::vector<FileRow>& rows() const noexcept { return rows_; }
    bool listing() const;              ///< a node's folder is still coming
    std::string status;

    void go(const Place& p, const std::string& dir);
    void go_path(const std::string& typed); ///< a path typed into the path box
    void open(const FileRow& r);       ///< a folder: go in; a file: nothing
    void up();
    void back();
    void refresh();
    /// Asks the bridge (and the config) which nodes are on the mesh.
    void find_nodes();

    // --- what is shown and picked --------------------------------------------------------
    std::string filter;
    SortBy sort = SortBy::Name;
    bool descending = false;
    std::vector<std::size_t> shown() const; ///< rows to draw, filtered and sorted
    std::set<std::string> picked;           ///< paths
    void pick_only(const std::string& path);
    void toggle_pick(const std::string& path);
    std::vector<FileRow> picked_rows() const;

    // --- on this box -----------------------------------------------------------------------
    bool new_folder(const std::string& name);
    bool rename(const std::string& path, const std::string& to);
    /// Moves to a .trash folder beside the share's root or in home; never deletes.
    bool to_trash(const std::string& path);

    // --- jobs -------------------------------------------------------------------------------
    /// Copies the picked files into the media folder (pulling them when they
    /// are on another node), reads their lengths, and hands them to the
    /// schedule's library in `category`.
    void ingest(const std::string& category);
    /// Adds the picked local files to the library where they are.
    void add_to_library(const std::string& category);
    /// Copies picked files from the node being looked at into the media folder.
    void copy_here();
    /// Sends the picked local files into a node's drop box.
    void send_to(const Place& node);
    /// Keeps the picked folder (or the one being looked at) on the node being
    /// looked at copied into the media folder here, by adding a sync rule to
    /// the mesh config. The mesh service runs it every few minutes; new files
    /// are copied in, nothing here is ever removed.
    bool keep_in_sync(int every_s = 300);

    std::vector<Transfer> transfers() const;
    /// Assets that finished ingest, for the library (taken once).
    std::vector<sched::Asset> take_assets();
    /// Picks up finished listings and jobs; true when something changed.
    bool poll();
    /// Waits for listings and jobs to finish (tests and scripted snapshots).
    void wait();

    // --- the watch folder -------------------------------------------------------------------
    /// Ingests each new file that lands in the mesh drop box (or the media
    /// folder's Incoming folder) once it has stopped growing.
    bool auto_ingest = false;
    std::string watch_category = "promo";
    std::string watch_dir() const;
    void tick(std::int64_t now_ms);

    const std::string& media_dir() const noexcept { return media_; }
    bool mesh_ready() const noexcept { return mesh_ok_; }

  private:
    struct Job;
    struct Listing;
    void list_local();
    void list_remote();
    void enqueue(std::shared_ptr<Job> j);
    void worker();
    void run(Job& j);

    FilesSetup setup_;
    std::string home_, media_;
    mesh::Config mesh_;
    std::string mesh_path_;
    bool mesh_ok_ = false;
    std::vector<Place> nodes_;

    Place place_;
    std::string dir_;
    std::vector<FileRow> rows_;
    std::vector<std::pair<Place, std::string>> history_;
    std::shared_ptr<Listing> pending_;
    std::shared_ptr<Listing> nodes_pending_;

    mutable std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::shared_ptr<Job>> queue_;
    std::vector<std::shared_ptr<Job>> jobs_;
    std::vector<sched::Asset> assets_;
    std::atomic<bool> stop_{false};
    std::uint64_t next_id_ = 1;
    bool busy_ = false;
    bool changed_ = false;
    std::thread thread_;

    // The watch folder: size seen last time, by path.
    std::int64_t next_watch_ = 0;
    std::vector<std::pair<std::string, std::uint64_t>> seen_;
    std::set<std::string> taken_;
};

/// A library id from a file name: lower case, words joined by dashes.
std::string asset_id_for(const std::string& file_name);

} // namespace playplay::console::detail
